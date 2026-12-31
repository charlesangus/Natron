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

#include "NativeWrite.h"

#include <algorithm>
#include <atomic>
#include <bitset>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

#include <OpenImageIO/imageio.h>

#include <QCoreApplication>
#include <QObject>
#include <QThread>
#include <QThreadPool>

#include <ofxImageEffect.h>
#include <ofxNatron.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/FileStampRegistry.h"
#include "Engine/Icc/IccColourSpaceMatch.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Channel/ChannelCopy.h"
#include "Engine/Nodes/IO/IoColorSpace.h"
#include "Engine/Nodes/IO/OiioReadSupport.h"
#include "Engine/Nodes/IO/OiioWriteSupport.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/OutputSchedulerThread.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"

NATRON_NAMESPACE_ENTER

namespace {
enum FrameRangeEnum {
    eFrameRangeUnion = 0,
    eFrameRangeProject,
    eFrameRangeManual
};

const int kMinBandPixels = 16384;

const double kMaxEvictedFrames = 1 << 16;

const std::size_t kMaxReadBackFiles = 4096;

void
setSecretAndDisabled(const KnobIPtr& knob,
                     bool secret)
{
    if (!knob) {
        return;
    }
    knob->setSecret(secret);
    knob->setAllDimensionsEnabled(!secret);
}

std::string
extensionOf(const std::string& path)
{
    return std::filesystem::path(path).extension().string();
}

std::string
viewNameOf(const std::vector<std::string>& names,
           ViewIdx view)
{
    const int index = view.value();

    return (index >= 0 && (std::size_t)index < names.size()) ? names[(std::size_t)index] : std::string();
}

struct ReadBackPlane {
    Image* target;
    RectI rect;
    std::string path;
    int subimage;
    std::vector<int> fileChannels; // one per component, -1 for a component the file lacks
    OCIO_NAMESPACE::ConstCPUProcessorRcPtr toWorking;
};

// Decodes the rows [y1, y2) of plane.rect into plane.target, through a staging buffer holding
// the file channels from the first to the last one the plane uses.
bool
decodeReadBackBand(const ReadBackPlane& plane,
                   Image::WriteAccess& access,
                   int nComps,
                   int y1,
                   int y2,
                   std::string* error)
{
    int lo = -1;
    int hi = -1;
    for (int c = 0; c < nComps; ++c) {
        const int idx = plane.fileChannels[(std::size_t)c];
        if (idx < 0) {
            continue;
        }
        lo = lo < 0 ? idx : std::min(lo, idx);
        hi = std::max(hi, idx);
    }
    const int width = plane.rect.width();
    if (lo < 0) {
        for (int y = y1; y < y2; ++y) {
            std::fill_n((float*)access.pixelAt(plane.rect.x1, y), (std::size_t)width * nComps, 0.f);
        }

        return true;
    }
    const int span = hi - lo + 1;
    const RectI window(plane.rect.x1, y1, plane.rect.x2, y2);
    std::vector<float> staging((std::size_t)width * (y2 - y1) * span);
    if (!OiioReadSupport::decode(plane.path, plane.subimage, lo, hi + 1, window, staging.data(), (std::size_t)width * span, error, FilePin::eDisk)) {
        return false;
    }
    for (int y = y1; y < y2; ++y) {
        const float* src = staging.data() + (std::size_t)(y - y1) * width * span;
        float* dst = (float*)access.pixelAt(plane.rect.x1, y);
        for (int x = 0; x < width; ++x) {
            for (int c = 0; c < nComps; ++c) {
                const int idx = plane.fileChannels[(std::size_t)c];
                dst[c] = idx < 0 ? 0.f : src[idx - lo];
            }
            src += span;
            dst += nComps;
        }
        if (plane.toWorking && !IoColorSpace::convertRow(*plane.toWorking, (float*)access.pixelAt(plane.rect.x1, y), width, nComps, error)) {
            return false;
        }
    }

    return true;
}

std::vector<ChoiceOption>
compressionOptions(const std::string& formatName)
{
    std::vector<ChoiceOption> options;
    const std::vector<OiioWriteSupport::CompressionChoice>& choices = OiioWriteSupport::compressionChoices(formatName);

    for (std::size_t i = 0; i < choices.size(); ++i) {
        options.push_back(ChoiceOption(choices[i].id, std::string(), choices[i].hint));
    }
    if (options.empty()) {
        options.push_back(ChoiceOption(kNatronWriteCompressionDefault));
    }

    return options;
}

// Every compression any writable format offers, for the menu a file name has not narrowed yet.
std::vector<ChoiceOption>
allCompressionOptions()
{
    std::vector<ChoiceOption> options;
    const std::vector<std::string>& extensions = OiioWriteSupport::writableExtensions();

    for (std::size_t e = 0; e < extensions.size(); ++e) {
        const std::vector<ChoiceOption> formatOptions = compressionOptions(OiioWriteSupport::formatNameForWritableExtension(extensions[e]));
        for (std::size_t i = 0; i < formatOptions.size(); ++i) {
            const bool known = std::any_of(options.begin(), options.end(), [&](const ChoiceOption& o) { return o.id == formatOptions[i].id; });
            if (!known) {
                options.push_back(formatOptions[i]);
            }
        }
    }
    if (options.empty()) {
        options.push_back(ChoiceOption(kNatronWriteCompressionDefault));
    }

    return options;
}

const char*
dataTypeLabel(OiioWriteSupport::DataType type)
{
    switch (type) {
    case OiioWriteSupport::DataType::UInt8:
        return "8 bits integer";
    case OiioWriteSupport::DataType::UInt10:
        return "10 bits integer";
    case OiioWriteSupport::DataType::UInt12:
        return "12 bits integer";
    case OiioWriteSupport::DataType::UInt16:
        return "16 bits integer";
    case OiioWriteSupport::DataType::Half:
        return "16 bits floating point";
    case OiioWriteSupport::DataType::UInt32:
        return "32 bits integer";
    case OiioWriteSupport::DataType::Float:
        return "32 bits floating point";
    case OiioWriteSupport::DataType::UInt64:
        return "64 bits integer";
    case OiioWriteSupport::DataType::Double:
        return "64 bits floating point";
    }

    return "";
}

std::vector<ChoiceOption>
bitDepthOptions(const std::vector<OiioWriteSupport::DataType>& types)
{
    std::vector<ChoiceOption> options;

    options.push_back(ChoiceOption(kNatronWriteBitDepthAuto, std::string(), "Guess from the output format"));
    for (std::size_t i = 0; i < types.size(); ++i) {
        options.push_back(ChoiceOption(OiioWriteSupport::dataTypeId(types[i]), dataTypeLabel(types[i]), std::string()));
    }

    return options;
}

std::vector<OiioWriteSupport::DataType>
allDataTypes()
{
    return {
        OiioWriteSupport::DataType::UInt8,
        OiioWriteSupport::DataType::UInt10,
        OiioWriteSupport::DataType::UInt12,
        OiioWriteSupport::DataType::UInt16,
        OiioWriteSupport::DataType::Half,
        OiioWriteSupport::DataType::UInt32,
        OiioWriteSupport::DataType::Float,
        OiioWriteSupport::DataType::UInt64,
        OiioWriteSupport::DataType::Double
    };
}

bool
sameIDs(const std::vector<ChoiceOption>& a,
        const std::vector<ChoiceOption>& b)
{
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].id != b[i].id) {
            return false;
        }
    }

    return true;
}

// Replaces the menu, keeping the chosen entry when the new menu has it and falling back to the
// first otherwise.
void
setMenu(const KnobChoicePtr& knob,
        const std::vector<ChoiceOption>& options)
{
    if (!knob || sameIDs(knob->getEntries_mt_safe(), options)) {
        return;
    }
    knob->populateChoices(options);
    const std::string active = knob->getActiveEntry().id;
    const bool kept = std::any_of(options.begin(), options.end(), [&](const ChoiceOption& o) { return o.id == active; });
    if (!kept) {
        knob->setValue(0);
    }
}

std::string
activeID(const KnobChoicePtr& knob)
{
    return knob ? knob->getActiveEntry().id : std::string();
}

// The first of a, b and c that names an entry of `names`, else the first entry: the fallback the
// viewer resolves its display and view with.
std::string
firstListedName(const std::vector<std::string>& names,
                const std::string& a,
                const std::string& b,
                const std::string& c)
{
    for (const std::string* name : { &a, &b, &c }) {
        if (!name->empty() && (std::find(names.begin(), names.end(), *name) != names.end())) {
            return *name;
        }
    }

    return names.empty() ? std::string() : names.front();
}

// The sample type a file of `formatName` is written with: the Bit Depth choice when the format
// holds it, else the format's own pick.
OiioWriteSupport::DataType
resolveDataType(const KnobChoicePtr& bitDepth,
                const std::string& formatName,
                const std::string& extension)
{
    OiioWriteSupport::DataType type = OiioWriteSupport::autoDataType(formatName, extension);
    OiioWriteSupport::DataType chosen;

    if (bitDepth && OiioWriteSupport::dataTypeFromId(activeID(bitDepth), &chosen)) {
        const std::vector<OiioWriteSupport::DataType>& valid = OiioWriteSupport::validDataTypes(formatName);
        if (std::find(valid.begin(), valid.end(), chosen) != valid.end()) {
            type = chosen;
        }
    }

    return type;
}

FileColorCategoryEnum
colorCategoryOf(OiioWriteSupport::DataType type,
                const std::string& extension)
{
    switch (type) {
    case OiioWriteSupport::DataType::Half:
    case OiioWriteSupport::DataType::Float:
    case OiioWriteSupport::DataType::Double:
        return eFileColorCategoryFloat;
    case OiioWriteSupport::DataType::UInt10:
    case OiioWriteSupport::DataType::UInt12:
    case OiioWriteSupport::DataType::UInt16: {
        std::string lower = extension;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); });

        return (lower == ".dpx" || lower == ".cin") ? eFileColorCategoryLog : eFileColorCategory16Bit;
    }
    case OiioWriteSupport::DataType::UInt32:
    case OiioWriteSupport::DataType::UInt64:
        return eFileColorCategory16Bit;
    default:
        return eFileColorCategory8Bit;
    }
}

struct FrameSource {
    const Image::ReadAccess* access;
    ImageBitDepthEnum depth;
    RectI bounds;
    int nComps;
    std::vector<int> channels;
    RectI window;
    std::size_t outOffset;
    std::size_t outStride;
    bool colour;
};

bool
coveredColumns(const FrameSource& frame,
               int y,
               int* x1,
               int* x2)
{
    const bool inRows = (y >= frame.bounds.y1) && (y < frame.bounds.y2);

    *x1 = inRows ? std::max(frame.window.x1, frame.bounds.x1) : frame.window.x2;
    *x2 = inRows ? std::min(frame.window.x2, frame.bounds.x2) : frame.window.x2;

    return *x2 > *x1;
}

template <typename SRCPIX>
void
convertRow(const FrameSource& frame,
           int y,
           float* out)
{
    const int nOut = (int)frame.channels.size();
    int x1 = 0;
    int x2 = 0;

    if (!coveredColumns(frame, y, &x1, &x2)) {
        return;
    }
    const SRCPIX* in = (const SRCPIX*)frame.access->pixelAt(x1, y);
    float* dst = out + (std::size_t)(x1 - frame.window.x1) * frame.outStride + frame.outOffset;
    for (int x = x1; x < x2; ++x, in += frame.nComps, dst += frame.outStride) {
        for (int c = 0; c < nOut; ++c) {
            const int s = frame.channels[(std::size_t)c];
            if (s >= 0) {
                dst[c] = Image::convertPixelDepth<SRCPIX, float>(in[s]);
            }
        }
    }
}

void
convertFileRow(const FrameSource& frame,
               int fileRow,
               float* out)
{
    // File rows run downwards from the top of the data window, Natron's upwards.
    const int y = frame.window.y2 - 1 - fileRow;

    switch (frame.depth) {
    case eImageBitDepthByte:
        convertRow<unsigned char>(frame, y, out);
        break;
    case eImageBitDepthShort:
        convertRow<unsigned short>(frame, y, out);
        break;
    default:
        convertRow<float>(frame, y, out);
        break;
    }
}

// Runs after convertFileRow(), converting in place the RGB it left in `out`.
bool
convertColourRow(const FrameSource& frame,
                 int fileRow,
                 const OCIO_NAMESPACE::CPUProcessor& processor,
                 std::vector<float>& scratch,
                 float* out,
                 std::string* error)
{
    int x1 = 0;
    int x2 = 0;

    if (frame.channels.size() < 3 || !coveredColumns(frame, frame.window.y2 - 1 - fileRow, &x1, &x2)) {
        return true;
    }
    const int count = x2 - x1;
    scratch.resize((std::size_t)count * 3);
    float* base = out + (std::size_t)(x1 - frame.window.x1) * frame.outStride + frame.outOffset;
    for (int i = 0; i < count; ++i) {
        std::copy(base + (std::size_t)i * frame.outStride, base + (std::size_t)i * frame.outStride + 3, scratch.begin() + (std::ptrdiff_t)i * 3);
    }
    if (!IoColorSpace::convertRow(processor, scratch.data(), count, 3, error)) {
        return false;
    }
    for (int i = 0; i < count; ++i) {
        std::copy(scratch.begin() + (std::ptrdiff_t)i * 3, scratch.begin() + (std::ptrdiff_t)i * 3 + 3, base + (std::size_t)i * frame.outStride);
    }

    return true;
}

template <typename SRCPIX, typename DSTPIX>
void
copyOutputRow(const unsigned char* srcRow,
              int srcComps,
              unsigned char* dstRow,
              int dstComps,
              int width,
              const std::vector<int>& srcChannels,
              bool identity)
{
    DSTPIX* out = (DSTPIX*)dstRow;
    if (identity) {
        std::memcpy(out, srcRow, (std::size_t)width * (std::size_t)dstComps * sizeof(DSTPIX));

        return;
    }
    if (!srcRow) {
        std::fill(out, out + (std::size_t)width * (std::size_t)dstComps, DSTPIX(0));

        return;
    }
    const SRCPIX* in = (const SRCPIX*)srcRow;
    for (int x = 0; x < width; ++x, in += srcComps, out += dstComps) {
        for (int c = 0; c < dstComps; ++c) {
            const int s = (c < (int)srcChannels.size()) ? srcChannels[(std::size_t)c] : -1;
            out[c] = (s >= 0) ? Image::convertPixelDepth<SRCPIX, DSTPIX>(in[s]) : DSTPIX(0);
        }
    }
}

typedef void (*CopyOutputRowFunc)(const unsigned char*, int, unsigned char*, int, int, const std::vector<int>&, bool);

template <typename DSTPIX>
CopyOutputRowFunc
copyOutputRowFrom(ImageBitDepthEnum srcDepth)
{
    switch (srcDepth) {
    case eImageBitDepthByte:
        return &copyOutputRow<unsigned char, DSTPIX>;
    case eImageBitDepthShort:
        return &copyOutputRow<unsigned short, DSTPIX>;
    case eImageBitDepthFloat:
        return &copyOutputRow<float, DSTPIX>;
    default:
        return NULL;
    }
}

CopyOutputRowFunc
copyOutputRowFor(ImageBitDepthEnum srcDepth,
                 ImageBitDepthEnum dstDepth)
{
    switch (dstDepth) {
    case eImageBitDepthByte:
        return copyOutputRowFrom<unsigned char>(srcDepth);
    case eImageBitDepthShort:
        return copyOutputRowFrom<unsigned short>(srcDepth);
    case eImageBitDepthFloat:
        return copyOutputRowFrom<float>(srcDepth);
    default:
        return NULL;
    }
}

// The rows are copied on the pool from addresses taken on the render thread, which alone holds
// the images' locks.
StatusEnum
copyRegion(const EffectInstance& effect,
           const Image& source,
           Image* dst,
           const RectI& rect,
           const std::vector<int>& srcChannels)
{
    const ImageBitDepthEnum srcDepth = source.getBitDepth();
    const CopyOutputRowFunc rowFunc = copyOutputRowFor(srcDepth, dst->getBitDepth());
    if (!rowFunc) {
        return eStatusFailed;
    }
    const int srcComps = (int)source.getComponentsCount();
    const int dstComps = (int)dst->getComponentsCount();
    bool identity = (srcDepth == dst->getBitDepth()) && (srcComps == dstComps) && ((int)srcChannels.size() >= dstComps);
    for (int c = 0; identity && (c < dstComps); ++c) {
        identity = srcChannels[(std::size_t)c] == c;
    }

    Image::ReadAccess src(&source);
    Image::WriteAccess out(dst);
    const int height = rect.height();
    std::vector<const unsigned char*> srcRows((std::size_t)height);
    std::vector<unsigned char*> dstRows((std::size_t)height);
    for (int y = rect.y1; y < rect.y2; ++y) {
        srcRows[(std::size_t)(y - rect.y1)] = src.pixelAt(rect.x1, y);
        dstRows[(std::size_t)(y - rect.y1)] = out.pixelAt(rect.x1, y);
    }

    const int width = rect.width();
    const int rowsPerChunk = std::max(1, kMinBandPixels / std::max(1, width));
    const int chunks = (height + rowsPerChunk - 1) / rowsPerChunk;
    RenderCancellation cancel(&effect);
    const std::function<void(int)> body = [&](int chunk) {
        const int first = chunk * rowsPerChunk;
        const int last = std::min(height, first + rowsPerChunk);
        for (int r = first; r < last; ++r) {
            if (!dstRows[(std::size_t)r]) {
                continue;
            }
            const bool rowIdentity = identity && srcRows[(std::size_t)r];
            rowFunc(srcRows[(std::size_t)r], srcComps, dstRows[(std::size_t)r], dstComps, width, srcChannels, rowIdentity);
        }
    };
    parallelForCancellable(chunks, appPTR->getNCPUsAvailableForEffect(), cancel, body);

    return eStatusOK;
}

StatusEnum
copyPlane(const EffectInstance& effect,
          const ImagePtr& source,
          const RectI& sourceBounds,
          const std::vector<int>& srcChannels,
          const ImagePtr& dst,
          const RectI& roi)
{
    const ImageBitDepthEnum dstDepth = dst->getBitDepth();
    const RectI both = source ? roi.intersect(sourceBounds) : RectI();
    const bool hasBoth = source && (both.x2 > both.x1) && (both.y2 > both.y1);

    if (hasBoth) {
        const StatusEnum stat = copyRegion(effect, *source, dst.get(), both, srcChannels);
        if (stat != eStatusOK) {
            return stat;
        }
    }

    std::vector<RectI> blank;
    if (!hasBoth) {
        blank.push_back(roi);
    } else {
        blank.push_back(RectI(roi.x1, roi.y1, roi.x2, both.y1));
        blank.push_back(RectI(roi.x1, both.y2, roi.x2, roi.y2));
        blank.push_back(RectI(roi.x1, both.y1, both.x1, both.y2));
        blank.push_back(RectI(both.x2, both.y1, roi.x2, both.y2));
    }
    for (std::size_t i = 0; i < blank.size(); ++i) {
        if ((blank[i].x2 > blank[i].x1) && (blank[i].y2 > blank[i].y1)) {
            const StatusEnum stat = ChannelCopy::copyChannels(NULL, dstDepth, dst.get(), blank[i], srcChannels, effect);
            if (stat != eStatusOK) {
                return stat;
            }
        }
    }

    return eStatusOK;
}

struct PlaneChannels {
    std::vector<int> source;
    std::vector<std::string> names;
};

// The colour row writes its selected channels as RGBA, RGB or alpha alone, whatever else the
// row has enabled, so a partial R/G/B selection still writes a whole RGB triple.
PlaneChannels
colourChannels(const ResolvedLayer* selection,
               int nComps,
               bool formatHasAlpha)
{
    static const char* const kNames[] = { "R", "G", "B", "A" };
    PlaneChannels ret;
    const bool full = (nComps == 3 || nComps == 4);
    bool alphaOnly = (nComps == 1);
    bool wantAlpha = true;
    if (selection && full) {
        alphaOnly = selection->channels.count() == 1 && selection->channels[3] && nComps == 4;
        wantAlpha = selection->channels[3];
    }
    if (alphaOnly) {
        ret.source.push_back(nComps - 1);
        ret.names.push_back("A");

        return ret;
    }
    for (int c = 0; c < nComps; ++c) {
        const bool isAlpha = (nComps == 4 && c == 3);
        if (isAlpha && (!formatHasAlpha || !wantAlpha)) {
            continue;
        }
        ret.source.push_back(c);
        ret.names.push_back(c < 4 ? kNames[c] : "C" + std::to_string(c));
    }

    return ret;
}

// Named layer.channel, the names the native Read regroups into the layer.
PlaneChannels
layerChannels(const ImageLayerDesc& layer,
              const ResolvedLayer* selection)
{
    PlaneChannels ret;
    const std::vector<std::string>& all = layer.getChannels();
    for (std::size_t c = 0; c < all.size(); ++c) {
        if (selection && !selection->isChannelSelected((int)c)) {
            continue;
        }
        ret.source.push_back((int)c);
        ret.names.push_back(layer.getLayerID() + "." + all[c]);
    }

    return ret;
}

const ResolvedLayer*
findSelection(const std::vector<ResolvedLayer>& selected,
              const ImageLayerDesc& layer)
{
    for (std::size_t i = 0; i < selected.size(); ++i) {
        if (layer.isColorLayer() ? selected[i].desc.isColorLayer() : (selected[i].desc.getLayerID() == layer.getLayerID())) {
            return &selected[i];
        }
    }

    return NULL;
}

// A non-colour layer the file gets only some channels of is a layer of those channels alone,
// under its own name, which is what the native Read makes of the file. The output declares it so,
// rather than the input's whole layer with the unwritten channels black.
ImageLayerDesc
writtenLayer(const ImageLayerDesc& layer,
             const PlaneChannels& channels)
{
    if (layer.isColorLayer() || ((int)channels.source.size() == layer.getNumComponents())) {
        return layer;
    }
    const std::vector<std::string>& all = layer.getChannels();
    std::vector<std::string> names;
    for (std::size_t i = 0; i < channels.source.size(); ++i) {
        names.push_back(all[(std::size_t)channels.source[i]]);
    }

    return ImageLayerDesc(layer.getLayerID(), names);
}

// `planes` indexes the candidates the file gets, colour first, and `channels` and `outputs` run
// alongside it. The encoder writes this plan and the output declares and shows it, so the two
// cannot disagree.
struct FilePlan {
    std::vector<int> planes;
    std::vector<PlaneChannels> channels;
    std::vector<ImageLayerDesc> outputs;
    std::vector<std::string> dropped;
};

int
plannedPlaneOf(const FilePlan& plan,
               const ImageLayerDesc& layer)
{
    for (std::size_t p = 0; p < plan.outputs.size(); ++p) {
        if (layer.isColorLayer() ? plan.outputs[p].isColorLayer() : (plan.outputs[p] == layer)) {
            return (int)p;
        }
    }

    return -1;
}

FilePlan
planFile(const std::vector<ImageLayerDesc>& candidates,
         const std::vector<ResolvedLayer>& selected,
         bool hasLayerKnob,
         const OiioWriteSupport::FormatCaps& caps)
{
    FilePlan plan;
    bool haveColor = false;

    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const ImageLayerDesc& layer = candidates[i];
        if (layer.getNumComponents() <= 0) {
            continue;
        }
        const ResolvedLayer* selection = findSelection(selected, layer);
        // The render is handed a colour plane even when no row selects colour.
        if (hasLayerKnob && !selection) {
            continue;
        }
        if (layer.isColorLayer()) {
            if (haveColor) {
                continue;
            }
            haveColor = true;
            plan.planes.insert(plan.planes.begin(), (int)i);
            plan.channels.insert(plan.channels.begin(), colourChannels(selection, layer.getNumComponents(), caps.alpha));
            plan.outputs.insert(plan.outputs.begin(), layer);
        } else {
            PlaneChannels channels = layerChannels(layer, selection);
            if (channels.source.empty()) {
                continue;
            }
            plan.planes.push_back((int)i);
            plan.outputs.push_back(writtenLayer(layer, channels));
            plan.channels.push_back(channels);
        }
    }
    // A format that cannot hold more than four channels keeps the colour row alone.
    if (!caps.nChannels) {
        while (plan.planes.size() > 1 || (plan.planes.size() == 1 && !haveColor)) {
            plan.dropped.push_back(candidates[(std::size_t)plan.planes.back()].getLayerID());
            plan.planes.pop_back();
            plan.channels.pop_back();
            plan.outputs.pop_back();
        }
    }

    return plan;
}

// The planner drops layers from the back of the plan, so reading `dropped` backwards gives them in
// the order they were listed.
std::string
droppedLayerNames(const FilePlan& plan)
{
    std::string names;

    for (std::size_t i = plan.dropped.size(); i-- > 0;) {
        names += (names.empty() ? "" : ", ") + plan.dropped[i];
    }

    return names;
}

// Without a writable format there is no file to mirror, so only the channel set restricts the output.
OiioWriteSupport::FormatCaps
outputCaps(const std::string& path)
{
    const std::string formatName = path.empty() ? std::string() : OiioWriteSupport::formatNameForWritableExtension(extensionOf(path));
    if (formatName.empty()) {
        OiioWriteSupport::FormatCaps caps;
        caps.alpha = true;
        caps.nChannels = true;

        return caps;
    }

    return OiioWriteSupport::capabilities(formatName);
}

enum PartSplitEnum {
    ePartSplitSingle = 0,
    ePartSplitViews,
    ePartSplitViewsLayers
};

bool
hasViewToken(const std::string& pattern)
{
    return pattern.find("%v") != std::string::npos || pattern.find("%V") != std::string::npos;
}

// OpenEXR names a channel of a non-first view of a multiView part after the view in the component
// before the channel: R becomes Right.R and diffuse.R becomes diffuse.Right.R.
std::string
viewChannelName(const std::string& channel,
                const std::string& view)
{
    const std::size_t dot = channel.rfind('.');

    return dot == std::string::npos ? view + "." + channel : channel.substr(0, dot + 1) + view + "." + channel.substr(dot + 1);
}

struct ViewPlane {
    FrameSource frame;
    std::vector<std::string> names;
    std::string label;
};

struct ViewPlanes {
    std::string view;
    std::vector<ViewPlane> planes;
};

struct PartLayout {
    std::vector<OiioWriteSupport::WritePart> parts;
    std::vector<std::vector<FrameSource>> frames;
};

// `base` is the spec of every part but for its channels.
PartLayout
layoutParts(const OIIO::ImageSpec& base,
            const std::vector<ViewPlanes>& views,
            PartSplitEnum split)
{
    struct Member {
        std::size_t view;
        std::size_t plane;
    };
    PartLayout layout;
    const bool multiView = views.size() > 1;

    const auto addPart = [&](const std::vector<Member>& members, bool prefixViews) {
        OiioWriteSupport::WritePart part;
        std::vector<std::string> names;
        std::vector<FrameSource> frames;
        int alpha = -1;

        for (std::size_t i = 0; i < members.size(); ++i) {
            const ViewPlane& plane = views[members[i].view].planes[members[i].plane];
            FrameSource frame = plane.frame;
            frame.outOffset = names.size();
            for (std::size_t c = 0; c < plane.names.size(); ++c) {
                if (alpha < 0 && plane.names[c] == "A" && !(prefixViews && members[i].view > 0)) {
                    alpha = (int)names.size();
                }
                names.push_back(prefixViews && members[i].view > 0 ? viewChannelName(plane.names[c], views[members[i].view].view) : plane.names[c]);
            }
            frames.push_back(frame);
        }
        for (std::size_t f = 0; f < frames.size(); ++f) {
            frames[f].outStride = names.size();
        }
        part.spec = base;
        part.spec.nchannels = (int)names.size();
        part.spec.channelnames = names;
        part.spec.alpha_channel = alpha;
        layout.parts.push_back(part);
        layout.frames.push_back(frames);
    };

    if (split == ePartSplitSingle) {
        std::vector<Member> members;
        for (std::size_t v = 0; v < views.size(); ++v) {
            for (std::size_t p = 0; p < views[v].planes.size(); ++p) {
                members.push_back(Member { v, p });
            }
        }
        addPart(members, true);
        if (multiView) {
            std::vector<OIIO::ustring> viewNames;
            for (std::size_t v = 0; v < views.size(); ++v) {
                viewNames.push_back(OIIO::ustring(views[v].view));
            }
            layout.parts[0].spec.attribute("multiView", OIIO::TypeDesc(OIIO::TypeDesc::STRING, (int)viewNames.size()), viewNames.data());
        }

        return layout;
    }
    for (std::size_t v = 0; v < views.size(); ++v) {
        if (split == ePartSplitViews) {
            std::vector<Member> members;
            for (std::size_t p = 0; p < views[v].planes.size(); ++p) {
                members.push_back(Member { v, p });
            }
            addPart(members, false);
            if (multiView) {
                layout.parts.back().spec.attribute("view", views[v].view);
            }
            continue;
        }
        for (std::size_t p = 0; p < views[v].planes.size(); ++p) {
            addPart(std::vector<Member>(1, Member { v, p }), false);
            OIIO::ImageSpec& spec = layout.parts.back().spec;
            if (multiView) {
                spec.attribute("view", views[v].view);
            }
            // OpenEXR wants every part of a file named uniquely, and a reader that finds no name
            // takes the synthesised one for the layer of the colour part.
            const std::string& label = views[v].planes[p].label;
            if (!label.empty()) {
                spec.attribute("oiio:subimagename", multiView ? label + "." + views[v].view : label);
            }
        }
    }

    return layout;
}
} // anonymous namespace

NativeWrite::NativeWrite(NodePtr node)
    : NativeEffectBase(node)
{
}

void
NativeWrite::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobOutputFilePtr filename = createKnob<KnobOutputFile>(tr("Filename"));
    filename->setName(kOfxImageEffectFileParamName);
    filename->setAsOutputImageFile();
    filename->setHintToolTip(tr("The image or image sequence to write."));
    filename->setIsMetadataSlave(true);
    filename->setShowsRewriteButton(false);
    page->addKnob(filename);
    _filename = filename;

    KnobBoolPtr overwrite = createKnob<KnobBool>(tr("Overwrite"));
    overwrite->setName(kNatronWriteParamOverwrite);
    overwrite->setHintToolTip(tr("Overwrite existing files when rendering."));
    overwrite->setDefaultValue(true);
    overwrite->setAnimationEnabled(false);
    page->addKnob(overwrite);
    _overwrite = overwrite;

    KnobBoolPtr clipToRoD = createKnob<KnobBool>(tr("Clip To ROD"));
    clipToRoD->setName(kNatronWriteParamClipToRoD);
    clipToRoD->setHintToolTip(tr("When checked, the pixels written are the input's region of definition rather than its format.\n"
                                 "Formats with a display window, such as EXR, keep the input's format as the display window and its region of definition as the data window."));
    clipToRoD->setDefaultValue(true);
    clipToRoD->setAnimationEnabled(false);
    page->addKnob(clipToRoD);
    _clipToRoD = clipToRoD;

    KnobChoicePtr frameRange = createKnob<KnobChoice>(tr("Frame Range"));
    frameRange->setName(kNatronWriteParamFrameRange);
    frameRange->setHintToolTip(tr("What frame range should be rendered."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kNatronWriteFrameRangeUnion, tr("Union of input ranges").toStdString(), tr("The union of all inputs frame ranges will be rendered.").toStdString()));
        options.push_back(ChoiceOption(kNatronWriteFrameRangeProject, tr("Project frame range").toStdString(), tr("The frame range delimited by the frame range of the project will be rendered.").toStdString()));
        options.push_back(ChoiceOption(kNatronWriteFrameRangeManual, tr("Manual").toStdString(), tr("The frame range will be the one defined by the first frame and last frame parameters.").toStdString()));
        frameRange->populateChoices(options);
    }
    frameRange->setDefaultValue(eFrameRangeProject);
    frameRange->setAnimationEnabled(false);
    page->addKnob(frameRange);
    _frameRange = frameRange;

    KnobIntPtr firstFrame = createKnob<KnobInt>(tr("First Frame"));
    firstFrame->setName(kNatronWriteParamFirstFrame);
    firstFrame->setHintToolTip(tr("The first frame to render, when the frame range is Manual."));
    firstFrame->setDefaultValue(0);
    firstFrame->setAnimationEnabled(false);
    firstFrame->disableSlider();
    firstFrame->setAddNewLine(false);
    page->addKnob(firstFrame);
    _firstFrame = firstFrame;

    KnobIntPtr lastFrame = createKnob<KnobInt>(tr("Last Frame"));
    lastFrame->setName(kNatronWriteParamLastFrame);
    lastFrame->setHintToolTip(tr("The last frame to render, when the frame range is Manual."));
    lastFrame->setDefaultValue(0);
    lastFrame->setAnimationEnabled(false);
    lastFrame->disableSlider();
    page->addKnob(lastFrame);
    _lastFrame = lastFrame;

    KnobIntPtr frameIncr = createKnob<KnobInt>(tr(kNatronWriteParamFrameStepLabel));
    frameIncr->setName(kNatronWriteParamFrameStep);
    frameIncr->setHintToolTip(tr(kNatronWriteParamFrameStepHint));
    frameIncr->setAnimationEnabled(false);
    frameIncr->setMinimum(1);
    frameIncr->setDefaultValue(1);
    page->addKnob(frameIncr);

    KnobChoicePtr outputTransform = createKnob<KnobChoice>(tr("Output Transform"));
    outputTransform->setName(kNatronWriteParamOutputTransform);
    outputTransform->setHintToolTip(tr("How the image is converted from the project's working space for the file. Colorspace "
                                       "converts it to the Colorspace below. Display and View writes it as a viewer showing "
                                       "the Output Display, Output View and Output Look renders it, through the same "
                                       "OpenColorIO display and view transform; the viewer's gain and gamma are not applied."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kNatronWriteOutputTransformColorspace, tr("Colorspace").toStdString(), tr("Convert to the Colorspace.").toStdString()));
        options.push_back(ChoiceOption(kNatronWriteOutputTransformDisplayView, tr("Display and View").toStdString(), tr("Apply the display and view transform the viewer applies.").toStdString()));
        outputTransform->populateChoices(options);
    }
    outputTransform->setDefaultValue(0);
    outputTransform->setAnimationEnabled(false);
    page->addKnob(outputTransform);
    _outputTransform = outputTransform;

    KnobStringPtr outputDisplay = createKnob<KnobString>(tr("Output Display"));
    outputDisplay->setName(kNatronWriteParamOutputDisplay);
    outputDisplay->setHintToolTip(tr("The OpenColorIO display Display and View writes for. Empty, or a display the config "
                                     "lacks, takes the project's default display."));
    outputDisplay->setAnimationEnabled(false);
    page->addKnob(outputDisplay);
    _outputDisplay = outputDisplay;

    KnobStringPtr outputView = createKnob<KnobString>(tr("Output View"));
    outputView->setName(kNatronWriteParamOutputView);
    outputView->setHintToolTip(tr("The view of the Output Display that Display and View writes through. Empty, or a view the "
                                  "display lacks, takes the project's default view."));
    outputView->setAnimationEnabled(false);
    page->addKnob(outputView);
    _outputView = outputView;

    KnobStringPtr outputLook = createKnob<KnobString>(tr("Output Look"));
    outputLook->setName(kNatronWriteParamOutputLook);
    outputLook->setHintToolTip(tr("The OpenColorIO look Display and View applies, as the viewer's Look does. Empty, or a look "
                                  "the config lacks, applies none."));
    outputLook->setAnimationEnabled(false);
    page->addKnob(outputLook);
    _outputLook = outputLook;

    OcioSpaceKnobs::Description outputSpace;
    outputSpace.name = kNatronWriteParamColorspace;
    outputSpace.label = tr("Colorspace");
    outputSpace.hint = tr("The OpenColorIO colorspace of the file. The image is converted to it from the project's "
                          "working space. Project default takes the colorspace the config's file rules give the file "
                          "name, else the project's default for files of its kind, and follows them as they change; "
                          "its label shows the colorspace it currently stands for. The config's default rule does not "
                          "count.");
    outputSpace.defaultHint = tr("The colorspace the config's file rules give the file name, else the project's default "
                                 "for files of its kind, following them as they change.");
    _outputSpace.create(this, page, outputSpace, [this]() { return automaticOutputSpace(); });

    KnobChoicePtr bitDepth = createKnob<KnobChoice>(tr("Bit Depth"));
    bitDepth->setName(kNatronWriteParamBitDepth);
    bitDepth->setHintToolTip(tr("Number of bits per sample in the file. Auto picks the depth from the output format."));
    bitDepth->populateChoices(bitDepthOptions(allDataTypes()));
    bitDepth->setDefaultValue(0);
    bitDepth->setAnimationEnabled(false);
    page->addKnob(bitDepth);
    _bitDepth = bitDepth;

    KnobChoicePtr compression = createKnob<KnobChoice>(tr("Compression"));
    compression->setName(kNatronWriteParamCompression);
    compression->setHintToolTip(tr("The compression of the file, for the formats that have a choice. Default lets the format decide."));
    compression->populateChoices(allCompressionOptions());
    compression->setDefaultValue(0);
    compression->setAnimationEnabled(false);
    page->addKnob(compression);
    _compression = compression;

    KnobIntPtr quality = createKnob<KnobInt>(tr("Quality"));
    quality->setName(kNatronWriteParamQuality);
    quality->setHintToolTip(tr("Indicates the quality of compression to use (0-100), for those plugins and compression methods that allow a variable amount of compression, with higher numbers indicating higher image fidelity. [JPEG, TIFF w/ JPEG comp., WEBP]"));
    quality->setMinimum(0);
    quality->setMaximum(100);
    quality->setDisplayMinimum(0);
    quality->setDisplayMaximum(100);
    quality->setDefaultValue(100);
    quality->setAnimationEnabled(false);
    page->addKnob(quality);
    _quality = quality;

    KnobDoublePtr dwa = createKnob<KnobDouble>(tr("Dwa Compression Level"));
    dwa->setName(kNatronWriteParamDWACompressionLevel);
    dwa->setHintToolTip(tr("Amount of compression when using Dreamworks DWAA or DWAB compression options. These lossy formats are variable in quality and can minimize the compression artifacts. Higher values will result in greater compression and likewise smaller file size, but increases the chance for artifacts. Values from 45 to 150 are usually correct for production shots, whereas HDR vacation photos could use up to 500. Values below 45 should give no visible improvement on photographs. [EXR w/ DWAa or DWAb comp.]"));
    dwa->setMinimum(0.);
    dwa->setMaximum(100000.);
    dwa->setDisplayMinimum(0.);
    dwa->setDisplayMaximum(500.);
    dwa->setDefaultValue(45.);
    dwa->setAnimationEnabled(false);
    page->addKnob(dwa);
    _dwaCompressionLevel = dwa;

    KnobIntPtr zip = createKnob<KnobInt>(tr("Zip Compression Level"));
    zip->setName(kNatronWriteParamZIPCompressionLevel);
    zip->setHintToolTip(tr("Compression level for zip/deflate compression, on a scale from 1 (fastest, minimal compression) to 9 (slowest, maximal compression) [EXR, TIFF or Zfile w/ zip or zips comp.]"));
    zip->setMinimum(1);
    zip->setMaximum(9);
    zip->setDisplayMinimum(1);
    zip->setDisplayMaximum(9);
    zip->setDefaultValue(4);
    zip->setAnimationEnabled(false);
    page->addKnob(zip);
    _zipCompressionLevel = zip;

    KnobChoicePtr tileSize = createKnob<KnobChoice>(tr("Tile Size"));
    tileSize->setName(kNatronWriteParamTileSize);
    tileSize->setHintToolTip(tr("Size of a tile in the output file for formats that support tiles. If scan-line based, the whole image will have a single tile."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("0", tr("Scan-Line Based").toStdString(), std::string()));
        options.push_back(ChoiceOption("64"));
        options.push_back(ChoiceOption("128"));
        options.push_back(ChoiceOption("256"));
        options.push_back(ChoiceOption("512"));
        tileSize->populateChoices(options);
    }
    tileSize->setDefaultValue(0);
    tileSize->setAnimationEnabled(false);
    page->addKnob(tileSize);
    _tileSize = tileSize;

    KnobChoicePtr partSplitting = createKnob<KnobChoice>(tr("Part Splitting"));
    partSplitting->setName(kNatronWriteParamPartSplitting);
    partSplitting->setHintToolTip(tr("Defines whether to separate views and layers in different EXR parts or not. Multi-part files can be opened only with applications supporting OpenEXR 2."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kNatronWritePartSplittingSingle, tr("Single Part").toStdString(), tr("All views and layers will be in the same part, ensuring compatibility with OpenEXR 1.x").toStdString()));
        options.push_back(ChoiceOption(kNatronWritePartSplittingViews, tr("Split Views").toStdString(), tr("All views will have their own part, and each part will contain all layers.").toStdString()));
        options.push_back(ChoiceOption(kNatronWritePartSplittingViewsLayers, tr("Split Views,Layers").toStdString(), tr("Each layer of each view will have its own part, which makes for the fastest decoding.").toStdString()));
        partSplitting->populateChoices(options);
    }
    partSplitting->setDefaultValue(0);
    partSplitting->setAnimationEnabled(false);
    page->addKnob(partSplitting);
    _partSplitting = partSplitting;

    // Its script name and its first entry are what OutputEffectInstance and Node look for.
    KnobChoicePtr views = createKnob<KnobChoice>(tr("Views"));
    views->setName(kNatronWriteParamViews);
    views->setHintToolTip(tr("Select the views to render. When choosing All, make sure the output filename does not have a %v or %V view pattern in which case each view would be written to a separate file."));
    views->populateChoices(std::vector<ChoiceOption>(1, ChoiceOption(kNatronWriteViewsAll)));
    views->setDefaultValue(0);
    views->setAnimationEnabled(false);
    page->addKnob(views);
    _views = views;

    KnobBoolPtr embedProfile = createKnob<KnobBool>(tr("Embed Profile"));
    embedProfile->setName(kNatronWriteParamEmbedProfile);
    embedProfile->setHintToolTip(tr("Embeds the ICC profile whose colours match those of the colourspace the file is written in, so that other applications show it as it looks here: sRGB, Adobe RGB compatible or Display P3. When none matches, the file has no profile and the node says so. Replaces any profile of the input's metadata. [JPEG, PNG, TIFF with integer samples]"));
    embedProfile->setDefaultValue(true);
    embedProfile->setAnimationEnabled(false);
    page->addKnob(embedProfile);
    _embedProfile = embedProfile;

    KnobIntPtr pixelsPerInch = createKnob<KnobInt>(tr("Pixels Per Inch"));
    pixelsPerInch->setName(kNatronWriteParamPixelsPerInch);
    pixelsPerInch->setHintToolTip(tr("The resolution the file states, which sets the size it prints at. 0 sets none, and the input's own resolution, if its metadata has one, is written. [JPEG, PNG, TIFF]"));
    pixelsPerInch->setMinimum(0);
    pixelsPerInch->setMaximum(100000);
    pixelsPerInch->setDisplayMinimum(0);
    pixelsPerInch->setDisplayMaximum(1200);
    pixelsPerInch->setDefaultValue(0);
    pixelsPerInch->setAnimationEnabled(false);
    page->addKnob(pixelsPerInch);
    _pixelsPerInch = pixelsPerInch;

    KnobChoicePtr metadata = createKnob<KnobChoice>(tr("Metadata"));
    metadata->setName(kNatronWriteParamMetadata);
    metadata->setHintToolTip(tr("Which metadata of the input image is written to the file. Formats without custom attributes (TIFF, JPEG, DPX) only take their standard tags, whatever the choice."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kNatronWriteMetadataNone, tr("No Metadata").toStdString(),
                                       tr("Write no metadata from the input.").toStdString()));
        options.push_back(ChoiceOption(kNatronWriteMetadataDefault, tr("Default Metadata").toStdString(),
                                       tr("Write only the keys that map to the file format's own attributes and standard tags, such as the timecode, EXIF fields, creator and comment.").toStdString()));
        options.push_back(ChoiceOption(kNatronWriteMetadataAllExceptInput, tr("All Metadata Except Input").toStdString(),
                                       tr("Write every key, including custom ones, under its full key name. The keys that describe the input file are left out: its path, frame, size and modification time, and its pixel aspect, width, height, bit depth, sample type and view names.").toStdString()));
        options.push_back(ChoiceOption(kNatronWriteMetadataAll, tr("All Metadata").toStdString(),
                                       tr("Write every key, including the keys that describe the input file. Its pixel aspect, width, height, bit depth, sample type and view names can contradict the file being written if the image has been changed since it was read.").toStdString()));
        metadata->populateChoices(options);
    }
    metadata->setDefaultValue(2);
    metadata->setAnimationEnabled(false);
    page->addKnob(metadata);
    _metadata = metadata;

    KnobBoolPtr readBack = createKnob<KnobBool>(tr(kNatronWriteParamReadBackLabel));
    readBack->setName(kNatronWriteParamReadBack);
    readBack->setHintToolTip(tr(kNatronWriteParamReadBackHint));
    readBack->setDefaultValue(false);
    readBack->setAnimationEnabled(false);
    readBack->setIsMetadataSlave(true);
    readBack->setAddNewLine(false);
    page->addKnob(readBack);
    _readBack = readBack;

    // Left to trigger a render: the evaluation retires the images and action results cached under
    // the old node hash, and the metadata is derived again from the files now on disk.
    KnobButtonPtr reload = createKnob<KnobButton>(tr("Reload"));
    reload->setName(kNatronWriteParamReload);
    reload->setHintToolTip(tr("Reads the written files again: forgets their headers and layers and the images read from "
                              "them, so a file changed on disk is what the node outputs. Only while Read Back is on."));
    reload->setIsMetadataSlave(true);
    reload->setAllDimensionsEnabled(false);
    page->addKnob(reload);
    _reload = reload;

    KnobStringPtr statusKnob = createKnob<KnobString>(tr("Read Back Status"));
    statusKnob->setName("readBackStatus");
    statusKnob->setHintToolTip(tr("Whether the node outputs the written file or needs a render first."));
    statusKnob->setAsLabel();
    statusKnob->setEvaluateOnChange(false);
    statusKnob->setIsPersistent(false);
    statusKnob->setSecret(true);
    page->addKnob(statusKnob);
    _readBackStatusKnob = statusKnob;

    // A render can keep this effect alive after its node is destroyed, and purging caches or refreshing
    // a menu then reaches the node, so the node scopes the connections. A render thread may also drop
    // the last reference while a slot is about to run on the main thread, so the slots hold the node,
    // and through it this effect, or skip once the node no longer holds this effect.
    NodePtr node = getNode();
    NodeWPtr weakNode = node;
    RenderEnginePtr engine = getRenderEngine();
    if (engine && node) {
        QObject::connect(engine.get(), &RenderEngine::renderFinished, node.get(), [this, weakNode](int) {
            NodePtr aliveNode = weakNode.lock();
            EffectInstancePtr alive = aliveNode ? aliveNode->getEffectInstance() : EffectInstancePtr();
            if (alive.get() == this) {
                onSequenceRenderFinished();
            }
        });
    }
    ProjectPtr project = getApp()->getProject();
    if (project && node) {
        QObject::connect(project.get(), &Project::projectViewsChanged, node.get(), [this, weakNode]() {
            NodePtr aliveNode = weakNode.lock();
            EffectInstancePtr alive = aliveNode ? aliveNode->getEffectInstance() : EffectInstancePtr();
            if (alive.get() == this) {
                refreshViewsMenu();
                _viewToKeep.clear();
            }
        });
        QObject::connect(project.get(), &Project::fileColorSpacesChanged, node.get(), [this, weakNode]() {
            NodePtr aliveNode = weakNode.lock();
            EffectInstancePtr alive = aliveNode ? aliveNode->getEffectInstance() : EffectInstancePtr();
            if (alive.get() == this) {
                _outputSpace.sourceChanged();
            }
        });
    }

    refreshOptions();
}

void
NativeWrite::onKnobsLoaded()
{
    _outputSpace.refreshMenu();
    _outputSpace.refreshProjectDefault();
    // The project's views may load after this node's knobs, so a saved view missing from the menu now stays chosen until they arrive.
    KnobChoicePtr views = _views.lock();
    const std::string saved = views ? views->getActiveEntry().id : std::string();
    _viewToKeep = saved == kNatronWriteViewsAll ? std::string() : saved;
    refreshOptions();
    refreshSublabel();
}

void
NativeWrite::refreshSublabel()
{
    KnobOutputFilePtr filename = _filename.lock();
    std::string pattern = filename ? filename->getValue() : std::string();
    const std::size_t slash = pattern.find_last_of('/');

    if (slash != std::string::npos) {
        pattern = pattern.substr(slash + 1);
    }
    setSublabel(pattern);
}

std::optional<std::string>
NativeWrite::automaticOutputSpace() const
{
    KnobOutputFilePtr filename = _filename.lock();
    const std::string path = filename ? filename->getValue() : std::string();

    // A Write without a file converts nothing.
    if (path.empty()) {
        return std::string();
    }
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    const std::string extension = extensionOf(path);
    const std::string formatName = OiioWriteSupport::formatNameForWritableExtension(extension);
    if (!project || formatName.empty()) {
        return std::nullopt;
    }
    const OiioWriteSupport::DataType type = resolveDataType(_bitDepth.lock(), formatName, extension);
    const std::string space = IoColorSpace::defaultOutputSpace(*project, path, colorCategoryOf(type, extension));
    if (space.empty()) {
        return std::nullopt;
    }

    return space;
}

StatusEnum
NativeWrite::getPreferredMetadataAt(double time,
                                    ViewIdx view,
                                    NodeMetadata& metadata)
{
    KnobOutputFilePtr filename = _filename.lock();
    if (!filename) {
        return eStatusOK;
    }
    // The file's format when this frame and view are read back from disk.
    std::string path;
    const std::shared_ptr<const OiioReadSupport::Header> header = readBackFrame(time, view, &path);
    if (!header) {
        // An RGBA input whose file gets no alpha, because the format has none or the channel set
        // leaves it out, makes an RGB output: the alpha is not in the file, so not in the output.
        if ((metadata.getComponentsType(-1) == eImageComponentsTypeColor) && (metadata.getNComps(-1) == 4) && getNode()->getLayerKnob()) {
            const ImageLayerDesc rgba = ImageLayerDesc::getRGBAComponents();
            ResolvedLayer colour;
            colour.desc = rgba;
            getColorWriteBits(rgba, &colour.channels);
            if (colour.channels.any()) {
                const FilePlan plan = planFile(std::vector<ImageLayerDesc>(1, rgba), std::vector<ResolvedLayer>(1, colour), true, outputCaps(filename->getValue()));
                if ((plan.channels.size() == 1) && (plan.channels[0].names.size() == 3)) {
                    metadata.setNComps(-1, 3);
                }
            }
        }

        return eStatusOK;
    }
    OiioReadSupport::PartChannels colour;
    const bool hasColour = OiioReadSupport::colourPartOf(*header, viewNameOf(getApp()->getProject()->getProjectViewNames(), view), &colour);
    const OIIO::ImageSpec& spec = header->subimages[hasColour ? (std::size_t)colour.subimage : 0];

    // OpenFX formats must start at (0, 0), so a positive display-window origin only widens the
    // format. Mirroring the display window within itself top to bottom always lands it at
    // [0, full_height), which is why full_y drops out.
    metadata.setOutputFormat(RectI(0, 0, spec.full_x + spec.full_width, spec.full_height));
    metadata.setPixelAspectRatio(-1, OiioReadSupport::pixelAspectOf(spec));
    if (hasColour) {
        metadata.setNComps(-1, OiioReadSupport::ColourChannels::of(colour.names, colour.index).nComps());
    }

    return eStatusOK;
}

void
NativeWrite::onCurrentFrameMetadataChanged(const NodeMetadata& metadata)
{
    NativeEffectBase::onCurrentFrameMetadataChanged(metadata);
    refreshViewsMenu();
}

void
NativeWrite::refreshViewsMenu()
{
    std::vector<ChoiceOption> options(1, ChoiceOption(kNatronWriteViewsAll));
    const std::vector<std::string> names = getApp()->getProject()->getProjectViewNames();

    for (std::size_t i = 0; i < names.size(); ++i) {
        options.push_back(ChoiceOption(names[i]));
    }
    if (!_viewToKeep.empty()) {
        if (std::find(names.begin(), names.end(), _viewToKeep) == names.end()) {
            options.push_back(ChoiceOption(_viewToKeep));
        } else {
            _viewToKeep.clear();
        }
    }
    setMenu(_views.lock(), options);
}

std::vector<ViewIdx>
NativeWrite::viewsToWrite(ViewIdx view) const
{
    const std::vector<ViewIdx> own(1, view);
    KnobOutputFilePtr filename = _filename.lock();
    KnobChoicePtr views = _views.lock();

    if (!filename || !views) {
        return own;
    }
    const std::string pattern = filename->getValue();
    const int nViews = getApp()->getProject()->getProjectViewsCount();
    if (hasViewToken(pattern) || nViews < 2 || views->getValue() != 0 || !OiioWriteSupport::paramVisibility(OiioWriteSupport::formatNameForWritableExtension(extensionOf(pattern)), std::string()).views) {
        return own;
    }
    // One render of view 0 stands for the whole file, so the other views' renders have nothing to write.
    if (view.value() != 0) {
        return std::vector<ViewIdx>();
    }
    std::vector<ViewIdx> all;
    for (int v = 0; v < nViews; ++v) {
        all.push_back(ViewIdx(v));
    }

    return all;
}

FramesNeededMap
NativeWrite::getFramesNeeded(double time,
                             ViewIdx view)
{
    std::string path;
    if (readBackFrame(time, view, &path)) {
        return FramesNeededMap();
    }
    FramesNeededMap ret = NativeEffectBase::getFramesNeeded(time, view);
    const std::vector<ViewIdx> views = viewsToWrite(view);
    FramesNeededMap::iterator input = ret.find(0);

    if ((views.size() > 1) && (input != ret.end())) {
        RangeD range;
        range.min = range.max = time;
        for (std::size_t v = 0; v < views.size(); ++v) {
            input->second[views[v]] = std::vector<RangeD>(1, range);
        }
    }

    return ret;
}

void
NativeWrite::getComponentsNeededAndProduced(double time,
                                            ViewIdx view,
                                            EffectInstance::ComponentsNeededMap* comps,
                                            double* passThroughTime,
                                            int* passThroughView,
                                            int* passThroughInputNb)
{
    EffectInstance::getComponentsNeededAndProduced(time, view, comps, passThroughTime, passThroughView, passThroughInputNb);

    std::list<ImageLayerDesc>& produced = (*comps)[-1];
    std::string path;
    const std::shared_ptr<const OiioReadSupport::Header> header = readBackFrame(time, view, &path);
    if (header) {
        for (EffectInstance::ComponentsNeededMap::iterator it = comps->begin(); it != comps->end(); ++it) {
            if (it->first >= 0) {
                it->second.clear();
            }
        }
        produced = readBackLayers(*header, time, view);

        return;
    }
    const std::vector<ImageLayerDesc> candidates(produced.begin(), produced.end());
    std::vector<ResolvedLayer> selected;
    const bool hasLayerKnob = getNode()->resolveLayerKnob(time, view, &selected);
    const KnobOutputFilePtr filename = _filename.lock();
    const FilePlan plan = planFile(candidates, selected, hasLayerKnob, outputCaps(filename ? filename->getValue() : std::string()));

    produced.assign(plan.outputs.begin(), plan.outputs.end());
}

std::vector<ImageLayerDesc>
NativeWrite::inputPlanes(double time,
                         ViewIdx view)
{
    EffectInstance::ComponentsNeededMap comps;
    double passThroughTime = time;
    int passThroughView = view.value();
    int passThroughInputNb = -1;

    EffectInstance::getComponentsNeededAndProduced(time, view, &comps, &passThroughTime, &passThroughView, &passThroughInputNb);
    const std::list<ImageLayerDesc>& planes = comps[-1];

    return std::vector<ImageLayerDesc>(planes.begin(), planes.end());
}

std::list<ImageLayerDesc>
NativeWrite::readBackLayers(const OiioReadSupport::Header& header,
                            double time,
                            ViewIdx view) const
{
    std::list<ImageLayerDesc> layers;
    ImageLayerDesc colourLayer;
    ImageLayerDesc pairedLayer;
    getLayersFromMetadata(*getRenderMetadata(time, view), -1, &colourLayer, &pairedLayer);

    const std::string viewName = viewNameOf(getApp()->getProject()->getProjectViewNames(), view);
    OiioReadSupport::PartChannels colourPart;
    if (OiioReadSupport::colourPartOf(header, viewName, &colourPart)) {
        layers.push_back(colourLayer.isColorLayer() ? colourLayer : ImageLayerDesc::mapNCompsToColorLayer(OiioReadSupport::ColourChannels::of(colourPart.names, colourPart.index).nComps()));
    }
    std::vector<OiioReadSupport::FileLayer> fileLayers;
    OiioReadSupport::fileLayers(header, &fileLayers, viewName);
    for (std::size_t i = 0; i < fileLayers.size(); ++i) {
        layers.push_back(fileLayers[i].desc);
    }

    return layers;
}

StatusEnum
NativeWrite::checkFrameToWrite(double time,
                               ViewIdx view)
{
    KnobOutputFilePtr filename = _filename.lock();
    KnobBoolPtr overwrite = _overwrite.lock();
    const std::string pattern = filename ? filename->getValue() : std::string();
    const std::string formatName = pattern.empty() ? std::string() : OiioWriteSupport::formatNameForWritableExtension(extensionOf(pattern));

    // A missing file name or an unsupported format is reported by the render action.
    if (formatName.empty() || !overwrite) {
        return eStatusOK;
    }
    if (!overwrite->getValue()) {
        std::error_code ec;
        const std::string path = filename->generateFileNameAtTime((SequenceTime)std::floor(time + 0.5), view).toStdString();
        if (std::filesystem::exists(std::filesystem::path(path), ec)) {
            return eStatusOK;
        }
    }
    std::vector<ResolvedLayer> selected;
    const bool hasLayerKnob = getNode()->resolveLayerKnob(time, view, &selected);
    const FilePlan plan = planFile(inputPlanes(time, view), selected, hasLayerKnob, OiioWriteSupport::capabilities(formatName));

    if (plan.planes.empty() && !plan.dropped.empty()) {
        setPersistentMessage(eMessageTypeError, tr("%1 can hold only the colour channels, and there are none to write: %2 cannot be written").arg(QString::fromStdString(formatName), QString::fromStdString(droppedLayerNames(plan))).toStdString());

        return eStatusFailed;
    }

    return eStatusOK;
}

void
NativeWrite::onEffectCreated(bool mayCreateFileDialog,
                             const CreateNodeArgs& /*args*/)
{
    // The host's hint says unselected channels pass through, which they do not here.
    const KnobIPtr channels = getNode()->getLayerKnob();
    if (channels) {
        channels->setHintToolTip(tr("The layers and channels this node writes to the file. The node's output, to the Viewer "
                                    "and to every node downstream, is what the file holds: a partial R/G/B selection writes "
                                    "and shows the whole RGB, a channel or layer the file format cannot hold is neither "
                                    "written nor shown, and no other layer passes through."));
    }

    KnobOutputFilePtr filename = _filename.lock();

    _outputSpace.refreshProjectDefault();
    if (filename && !filename->getValue().empty()) {
        rejectUnsupportedFormat(filename->getValue());

        return;
    }
    if (!mayCreateFileDialog || !filename || getApp()->isBackground()
        || !appPTR->getCurrentSettings()->isFileDialogEnabledForNewWriters()) {
        return;
    }
    const std::string path = getApp()->saveImageFileDialog();
    if (path.empty()) {
        throw std::runtime_error("");
    }
    filename->setValue(path);
}

bool
NativeWrite::readBackAvailable() const
{
    const KnobOutputFilePtr filename = _filename.lock();
    const std::string pattern = filename ? filename->getValue() : std::string();

    // A display-referred file has no inverse back to the working space in general, so it cannot
    // stand in for the input.
    return !pattern.empty() && OiioWriteSupport::formatNameForWritableExtension(extensionOf(pattern)) == "openexr" && !writesDisplayView();
}

bool
NativeWrite::readBackActive() const
{
    const KnobBoolPtr readBack = _readBack.lock();

    return readBack && readBack->getValue() && readBackAvailable() && !isDoingSequentialRender();
}

bool
NativeWrite::servesDownstream() const
{
    const KnobBoolPtr readBack = _readBack.lock();

    return readBack && readBack->getValue() && readBackAvailable();
}

std::string
NativeWrite::outputHashText(U64 hash)
{
    char text[17];
    std::snprintf(text, sizeof(text), "%016llx", (unsigned long long)hash);

    return std::string(text);
}

std::shared_ptr<const OiioReadSupport::Header>
NativeWrite::readBackFrame(double time,
                           ViewIdx view,
                           std::string* path) const
{
    path->clear();
    if (!readBackActive()) {
        return std::shared_ptr<const OiioReadSupport::Header>();
    }
    const KnobOutputFilePtr filename = _filename.lock();
    const std::string candidate = filename ? filename->generateFileNameAtTime((SequenceTime)std::floor(time + 0.5), view).toStdString() : std::string();
    if (candidate.empty()) {
        return std::shared_ptr<const OiioReadSupport::Header>();
    }
    const ReadBackFile file = readBackFile(candidate);
    if (!file.header || (file.storedHash != outputHashText(getOutputContentHash()))) {
        return std::shared_ptr<const OiioReadSupport::Header>();
    }
    *path = candidate;

    return file.header;
}

bool
NativeWrite::resolveReadBackStatus(double time,
                                   ViewIdx view,
                                   bool readsDisk,
                                   std::string* path,
                                   ReadBackStatusEnum* status) const
{
    path->clear();
    const KnobBoolPtr readBack = _readBack.lock();
    if (!readBack || !readBack->getValue() || !readBackAvailable()) {
        *status = eReadBackStatusOff;

        return true;
    }
    if (isDoingSequentialRender()) {
        *status = eReadBackStatusRendering;

        return true;
    }
    const KnobOutputFilePtr filename = _filename.lock();
    const std::string candidate = filename ? filename->generateFileNameAtTime((SequenceTime)std::floor(time + 0.5), view).toStdString() : std::string();
    if (candidate.empty()) {
        *status = eReadBackStatusNoFile;

        return true;
    }
    *path = candidate;
    ReadBackFile file;
    std::uint64_t purges = 0;
    if (!cachedReadBackFile(candidate, &file, &purges)) {
        if (!readsDisk) {
            return false;
        }
        file = loadReadBackFile(candidate);
        storeReadBackFile(candidate, file, purges);
    }
    if (!file.header) {
        *status = eReadBackStatusFileMissing;
    } else {
        *status = (file.storedHash == outputHashText(getOutputContentHash())) ? eReadBackStatusServing : eReadBackStatusFileStale;
    }

    return true;
}

NativeWrite::ReadBackStatusEnum
NativeWrite::readBackStatus(double time,
                            ViewIdx view,
                            std::string* path) const
{
    ReadBackStatusEnum status = eReadBackStatusOff;
    resolveReadBackStatus(time, view, true, path, &status);

    return status;
}

std::string
NativeWrite::readBackStatusText() const
{
    std::string path;
    const ReadBackStatusEnum status = readBackStatus(getApp()->getTimeLine()->currentFrame(), ViewIdx(0), &path);

    return readBackStatusTextOf(status, path);
}

std::string
NativeWrite::readBackStatusTextOf(ReadBackStatusEnum status,
                                  const std::string& path)
{
    std::string name = path;
    const std::size_t slash = name.find_last_of('/');
    if (slash != std::string::npos) {
        name = name.substr(slash + 1);
    }
    const QString file = QString::fromStdString(name);

    switch (status) {
    case eReadBackStatusOff:
        return std::string();
    case eReadBackStatusServing:
        return tr("Serving file %1").arg(file).toStdString();
    case eReadBackStatusNoFile:
        return tr("Needs render: no file name").toStdString();
    case eReadBackStatusFileMissing:
        return tr("Needs render: file missing (%1)").arg(file).toStdString();
    case eReadBackStatusFileStale:
        return tr("Needs render: file is stale (%1)").arg(file).toStdString();
    case eReadBackStatusRendering:
        return tr("Writing the sequence").toStdString();
    }

    return std::string();
}

void
NativeWrite::refreshReadBackStatus()
{
    const KnobStringPtr knob = _readBackStatusKnob.lock();
    if (!knob) {
        return;
    }
    std::string path;
    ReadBackStatusEnum status = eReadBackStatusOff;
    const double time = getApp()->getTimeLine()->currentFrame();
    // The header is read off the main thread, as stepping through frames looks at a new file each.
    if (!resolveReadBackStatus(time, ViewIdx(0), !qApp, &path, &status)) {
        loadReadBackFileInBackground(path);

        return;
    }
    const std::string text = readBackStatusTextOf(status, path);
    knob->setSecret(text.empty());
    if (knob->getValue() != text) {
        knob->setValue(text);
    }
}

void
NativeWrite::scheduleReadBackStatusRefresh()
{
    if (_readBackStatusPending.exchange(true)) {
        return;
    }
    const NodePtr node = getNode();
    if (!node) {
        _readBackStatusPending = false;

        return;
    }
    NodeWPtr weakNode = node;
    // The hash is mid-recompute when the hook fires, so the label is set once it settled.
    QMetaObject::invokeMethod(node.get(), [this, weakNode]() {
        NodePtr aliveNode = weakNode.lock();
        EffectInstancePtr alive = aliveNode ? aliveNode->getEffectInstance() : EffectInstancePtr();
        if (alive.get() == this) {
            _readBackStatusPending = false;
            refreshReadBackStatus();
        } }, Qt::QueuedConnection);
}

void
NativeWrite::onNodeHashChanged(U64 hash)
{
    NativeEffectBase::onNodeHashChanged(hash);
    scheduleReadBackStatusRefresh();
}

void
NativeWrite::loadReadBackFileInBackground(const std::string& path)
{
    if (!_readBackLoads.insert(path).second) {
        return;
    }
    std::uint64_t purges = 0;
    {
        std::lock_guard<std::mutex> lock(_readBackFilesMutex);
        purges = _readBackFilesPurges;
    }
    NodeWPtr weakNode = getNode();
    QThreadPool::globalInstance()->start([weakNode, path, purges]() {
        const ReadBackFile file = loadReadBackFile(path);
        QMetaObject::invokeMethod(qApp, [weakNode, path, purges, file]() {
            NodePtr node = weakNode.lock();
            NativeWrite* effect = node ? dynamic_cast<NativeWrite*>(node->getEffectInstance().get()) : NULL;
            if (!effect) {
                return;
            }
            effect->_readBackLoads.erase(path);
            effect->storeReadBackFile(path, file, purges);
            effect->refreshReadBackStatus(); }, Qt::QueuedConnection);
    });
}

bool
NativeWrite::cachedReadBackFile(const std::string& path,
                                ReadBackFile* file,
                                std::uint64_t* purges) const
{
    std::lock_guard<std::mutex> lock(_readBackFilesMutex);
    const std::map<std::string, ReadBackFile>::const_iterator it = _readBackFiles.find(path);
    *purges = _readBackFilesPurges;
    if (it == _readBackFiles.end()) {
        return false;
    }
    *file = it->second;

    return true;
}

void
NativeWrite::storeReadBackFile(const std::string& path,
                               const ReadBackFile& file,
                               std::uint64_t purges) const
{
    std::lock_guard<std::mutex> lock(_readBackFilesMutex);
    // A purge during the read may have been for a file rewritten after it was looked at.
    if (purges == _readBackFilesPurges) {
        if ((_readBackFiles.size() >= kMaxReadBackFiles) && (_readBackFiles.find(path) == _readBackFiles.end())) {
            _readBackFiles.clear();
        }
        _readBackFiles[path] = file;
    }
}

NativeWrite::ReadBackFile
NativeWrite::readBackFile(const std::string& path) const
{
    ReadBackFile file;
    std::uint64_t purges = 0;
    if (!cachedReadBackFile(path, &file, &purges)) {
        file = loadReadBackFile(path);
        storeReadBackFile(path, file, purges);
    }

    return file;
}

NativeWrite::ReadBackFile
NativeWrite::loadReadBackFile(const std::string& path)
{
    ReadBackFile file;
    std::error_code ec;
    if (std::filesystem::is_regular_file(std::filesystem::path(path), ec)) {
        std::string error;
        const std::shared_ptr<const OiioReadSupport::Header> header = OiioReadSupport::readHeader(path, &error, FilePin::eDisk);
        if (header && !header->subimages.empty()) {
            file.header = header;
            // Every part of the file carries the attribute, so the first one speaks for the file.
            file.storedHash = header->subimages[0].get_string_attribute(kNatronWriteOutputHashAttribute);
        }
    }

    return file;
}

U64
NativeWrite::getOutputContentHash() const
{
    const KnobBoolPtr readBack = _readBack.lock();
    std::vector<std::pair<std::string, U64>> knobs;
    bool hasExpression = false;
    // Read by the render threads, which write this hash into the file.
    const KnobsVec all = getKnobs_mt_safe();
    for (KnobsVec::const_iterator it = all.begin(); it != all.end(); ++it) {
        const KnobIPtr& knob = *it;
        if (!knob || !knob->isRenderHashed() || (knob == readBack)) {
            continue;
        }
        bool knobHasExpression = false;
        bool readsOutsideKnob = false;
        knob->getContentHashDependencies(&knobHasExpression, &readsOutsideKnob);
        hasExpression = hasExpression || knobHasExpression;
        knobs.push_back(std::make_pair(knob->getName(), knob->getContentHash()));
    }
    std::sort(knobs.begin(), knobs.end());

    ContentHasher h;
    h.appendString("natron:writeOutput");
    h.appendString(getPluginID());
    const Plugin* plugin = getNode()->getPlugin();
    h.appendBool(plugin != NULL);
    if (plugin) {
        h.appendI64(plugin->getMajorVersion());
        h.appendI64(plugin->getMinorVersion());
        h.appendU64(plugin->getBinaryContentStamp());
    }
    h.appendU64(knobs.size());
    for (std::size_t i = 0; i < knobs.size(); ++i) {
        h.appendString(knobs[i].first);
        h.appendU64(knobs[i].second);
    }
    h.appendBool(hasExpression);
    if (hasExpression) {
        h.appendString(getNode()->getFullyQualifiedName());
    }
    const EffectInstancePtr input = getInput(0);
    h.appendU64(input ? input->getRenderHash() : 0);
    ProjectPtr project = getApp()->getProject();
    if (hasExpression || dependsOnProjectFrameRange()) {
        double first = 0., last = 0.;
        project->getFrameRange(&first, &last);
        h.appendDouble(first);
        h.appendDouble(last);
    }
    h.appendU64(project->getContentDigest());
    _outputSpace.appendHash(h);

    return h.finalize();
} // NativeWrite::getOutputContentHash

void
NativeWrite::appendNodeContentHash(ContentHasher& h) const
{
    _outputSpace.appendHash(h);
    if (writesDisplayView()) {
        // Empty names follow the project's defaults, which the knobs hold no trace of.
        std::string display, view, look;
        resolvedOutputDisplayView(&display, &view, &look);
        h.appendString(display);
        h.appendString(view);
        h.appendString(look);
    }
    if (servesDownstream()) {
        // The file read back is part of the output, keyed by its identity on disk as the Read's
        // files are: pinned until Reload, so a finished render keeps the hash, and taken afresh in
        // a new session, so a file changed meanwhile is not served from the disk cache.
        const KnobOutputFilePtr filename = _filename.lock();
        const std::string pattern = filename ? filename->getResolvedPattern() : std::string();
        FileStampRegistry& registry = FileStampRegistry::instance();
        h.appendU64(pattern.empty() ? 0 : (FileStampRegistry::hasFramePattern(pattern) ? registry.sequenceStamp(pattern) : registry.stamp(pattern)));
    }
}

std::string
NativeWrite::colorspace() const
{
    return _outputSpace.space();
}

bool
NativeWrite::writesDisplayView() const
{
    return activeID(_outputTransform.lock()) == kNatronWriteOutputTransformDisplayView;
}

void
NativeWrite::resolvedOutputDisplayView(std::string* display,
                                       std::string* view,
                                       std::string* look) const
{
    const KnobStringPtr displayKnob = _outputDisplay.lock();
    const KnobStringPtr viewKnob = _outputView.lock();
    const KnobStringPtr lookKnob = _outputLook.lock();
    const std::string chosenDisplay = displayKnob ? displayKnob->getValue() : std::string();
    const std::string chosenView = viewKnob ? viewKnob->getValue() : std::string();
    const std::string chosenLook = lookKnob ? lookKnob->getValue() : std::string();
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    ProjectColorManagementPtr colorManagement = project ? project->getColorManagement() : ProjectColorManagementPtr();
    std::string resolvedDisplay, resolvedView, resolvedLook;

    if (colorManagement) {
        std::string projectDisplay, projectView;
        project->getDefaultDisplayView(&projectDisplay, &projectView);
        resolvedDisplay = firstListedName(colorManagement->getDisplays(), chosenDisplay, projectDisplay, colorManagement->getDefaultDisplay());
        resolvedView = firstListedName(colorManagement->getViews(resolvedDisplay), chosenView, projectView, colorManagement->getDefaultView(resolvedDisplay));
        const std::vector<std::string> looks = colorManagement->getLooks();
        if (std::find(looks.begin(), looks.end(), chosenLook) != looks.end()) {
            resolvedLook = chosenLook;
        }
    }
    if (display) {
        *display = resolvedDisplay;
    }
    if (view) {
        *view = resolvedView;
    }
    if (look) {
        *look = resolvedLook;
    }
}

bool
NativeWrite::writesSceneReferredSamples() const
{
    KnobOutputFilePtr filename = _filename.lock();
    const std::string path = filename ? filename->getValue() : std::string();
    const std::string extension = extensionOf(path);
    const std::string formatName = path.empty() ? std::string() : OiioWriteSupport::formatNameForWritableExtension(extension);
    if (formatName.empty()) {
        return false;
    }

    const FileColorCategoryEnum category = colorCategoryOf(resolveDataType(_bitDepth.lock(), formatName, extension), extension);

    return (category == eFileColorCategoryFloat) || (category == eFileColorCategoryLog);
}

bool
NativeWrite::outputProcessor(double time,
                             OCIO_NAMESPACE::ConstCPUProcessorRcPtr* processor,
                             std::string* tag,
                             std::string* error) const
{
    processor->reset();
    tag->clear();
    const ProjectPtr project = getApp()->getProject();
    if (!writesDisplayView()) {
        const std::string outputSpace = _outputSpace.space();
        if (!outputSpace.empty()) {
            *tag = IoColorSpace::fileTag(*project, outputSpace);
        }

        return IoColorSpace::processor(*project, _outputSpace.workingSpace(), outputSpace, _outputSpace.contextVariables(time), processor, error);
    }

    const ProjectColorManagementPtr colorManagement = project->getColorManagement();
    if (!colorManagement) {
        *error = tr("No OpenColorIO config is loaded").toStdString();

        return false;
    }
    std::string display, view, look;
    resolvedOutputDisplayView(&display, &view, &look);
    // The viewer's own processor, from the cache it shares, so the file holds what the viewer
    // shows, not a rebuild of the transform that could be optimised differently.
    std::string processorError;
    const ProjectColorManagement::DisplayProcessorPtr shown = colorManagement->getDisplayProcessor(project->getWorkingColorSpace(), display, view, look, &processorError);
    if (!shown || !shown->cpu) {
        *error = tr("The display and view transform %1 / %2 cannot be built: %3").arg(QString::fromStdString(display), QString::fromStdString(view), QString::fromStdString(processorError)).toStdString();

        return false;
    }
    *processor = shown->cpu;
    const std::string space = fileColourSpace(colorManagement->getConfig());
    if (!space.empty()) {
        *tag = IoColorSpace::fileTag(*project, space);
    }

    return true;
}

std::string
NativeWrite::fileColourSpace(const OCIO_NAMESPACE::ConstConfigRcPtr& config) const
{
    if (!writesDisplayView()) {
        return _outputSpace.space();
    }
    if (!config) {
        return std::string();
    }
    std::string display, view;
    resolvedOutputDisplayView(&display, &view, NULL);
    const char* displaySpace = config->getDisplayViewColorSpaceName(display.c_str(), view.c_str());
    if (!displaySpace || !*displaySpace) {
        return std::string();
    }
    // Shared views name their colourspace by this token, and OpenColorIO hands it back as is.
    const std::string named = std::strcmp(displaySpace, OCIO_NAMESPACE::OCIO_VIEW_USE_DISPLAY_NAME) == 0 ? display : std::string(displaySpace);

    return IoColorSpace::nameInConfig(config, named);
}

NativeWrite::EmbeddedProfile
NativeWrite::embeddedProfile() const
{
    EmbeddedProfile embedded;
    const KnobBoolPtr embedKnob = _embedProfile.lock();
    const KnobOutputFilePtr filename = _filename.lock();
    if (!embedKnob || !embedKnob->getValue() || !filename) {
        return embedded;
    }
    const std::string path = filename->getValue();
    const std::string formatName = path.empty() ? std::string() : OiioWriteSupport::formatNameForWritableExtension(extensionOf(path));
    if (!OiioWriteSupport::takesProfile(formatName) || writesSceneReferredSamples()) {
        return embedded;
    }
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    const ProjectColorManagementPtr colorManagement = project ? project->getColorManagement() : ProjectColorManagementPtr();
    const OCIO_NAMESPACE::ConstConfigRcPtr config = colorManagement ? colorManagement->getConfig() : OCIO_NAMESPACE::ConstConfigRcPtr();
    if (!config) {
        return embedded;
    }
    const std::string space = fileColourSpace(config);
    OCIO_NAMESPACE::ConstColorSpaceRcPtr colourSpace;
    try {
        colourSpace = space.empty() ? OCIO_NAMESPACE::ConstColorSpaceRcPtr() : config->getColorSpace(space.c_str());
    } catch (const OCIO_NAMESPACE::Exception&) {
        colourSpace.reset();
    }
    if (!colourSpace || colourSpace->isData()) {
        return embedded;
    }
    const std::optional<IccProfile::Builtin> builtin = IccColourSpaceMatch::builtinFor(config, space);
    if (builtin) {
        embedded.profile = IccProfile::builtin(*builtin);
        embedded.sRGB = *builtin == IccProfile::eBuiltinSRGB;
    }
    if (embedded.profile) {
        return embedded;
    }
    if (writesDisplayView()) {
        std::string display, view;
        resolvedOutputDisplayView(&display, &view, NULL);
        embedded.warning = tr("No built-in ICC profile matches the colours of the display %1 with the view %2, so the file has no profile").arg(QString::fromStdString(display), QString::fromStdString(view)).toStdString();
    } else {
        embedded.warning = tr("No built-in ICC profile matches the colours of %1, so the file has no profile").arg(QString::fromStdString(space)).toStdString();
    }

    return embedded;
}

bool
NativeWrite::isInputOptional(int inputNb) const
{
    return readBackActive() || NativeEffectBase::isInputOptional(inputNb);
}

bool
NativeWrite::outputFollowsLayerKnob(double time,
                                    ViewIdx view) const
{
    std::string path;

    return !readBackFrame(time, view, &path);
}

void
NativeWrite::refreshReadBackState()
{
    const KnobBoolPtr readBack = _readBack.lock();
    const KnobButtonPtr reload = _reload.lock();
    const bool available = readBackAvailable();
    const bool on = available && readBack && readBack->getValue();

    setSecretAndDisabled(readBack, !available);
    if (reload) {
        reload->setSecret(!available);
        reload->setAllDimensionsEnabled(on);
    }
    scheduleReadBackStatusRefresh();
}

void
NativeWrite::purgeCaches()
{
    {
        std::lock_guard<std::mutex> lock(_readBackFilesMutex);
        _readBackFiles.clear();
        ++_readBackFilesPurges;
    }
    {
        std::lock_guard<std::mutex> lock(_writeScratchMutex);
        _writeScratch.clear();
    }
    // The shared header cache parses a file again when its time or size changed; this also
    // catches a file rewritten within one tick of the clock at the same size.
    const KnobOutputFilePtr filename = _filename.lock();
    double first = 0.;
    double last = 0.;
    getFrameRange(&first, &last);
    if (filename && !filename->getValue().empty() && (last - first < kMaxEvictedFrames)) {
        const int nViews = std::max(1, getApp()->getProject()->getProjectViewsCount());
        std::vector<std::string> paths;
        for (double frame = std::floor(first); frame <= last; frame += 1.) {
            for (int v = 0; v < nViews; ++v) {
                paths.push_back(filename->generateFileNameAtTime((SequenceTime)frame, ViewIdx(v)).toStdString());
            }
        }
        OiioReadSupport::evictHeaders(paths);
    }
    invalidateOutputMetadata();
    clearActionsCache();
    // A file read or rewritten under an unchanged hash makes the node show other pixels than the
    // images cached under that hash hold. The removal blocks: the evaluation that follows renders
    // under the same hashes, and a removal queued for the cleaner thread can lose that race, so
    // the render finds the old images and the viewer keeps them.
    NodePtr node = getNode();
    node->removeAllImagesFromCache(true);

    // Neither do the hashes downstream change, yet what those nodes cached was derived from what
    // this one showed before: the layers they pass through and the images they rendered.
    std::unordered_set<const Node*> visited;
    NodesList toVisit;
    node->getOutputsWithGroupRedirection(toVisit);
    while (!toVisit.empty()) {
        NodePtr output = toVisit.front();
        toVisit.pop_front();
        if (!output || !visited.insert(output.get()).second) {
            continue;
        }
        EffectInstancePtr effect = output->getEffectInstance();
        if (effect) {
            effect->clearActionsCache();
        }
        output->removeAllImagesFromCache(true);
        output->getOutputsWithGroupRedirection(toVisit);
    }
}

void
NativeWrite::markNodeHashDirty()
{
    const NodePtr node = getNode();
    if (node) {
        node->markHashDirty();
    }
}

void
NativeWrite::reloadWrittenFiles()
{
    const KnobOutputFilePtr filename = _filename.lock();
    const std::string pattern = filename ? filename->getResolvedPattern() : std::string();
    if (!pattern.empty()) {
        FileStampRegistry::instance().invalidate(pattern);
        KnobFile::reloadNodesReadingFiles(std::vector<std::string>(1, pattern), this);
    }
    purgeCaches();
    markNodeHashDirty();
    scheduleReadBackStatusRefresh();
    clearPersistentMessage(false);
}

void
NativeWrite::refreshStaleWrittenFiles()
{
    if (!qApp || (QThread::currentThread() != qApp->thread()) || isDoingSequentialRender() || !servesDownstream()) {
        return;
    }
    const AppInstancePtr app = getApp();
    if (!app || app->isReplayingUndo() || !app->getProject() || app->getProject()->isLoadingProject()) {
        return;
    }
    const KnobOutputFilePtr filename = _filename.lock();
    const std::string pattern = filename ? filename->getResolvedPattern() : std::string();
    if (pattern.empty() || !FileStampRegistry::instance().isRecordedAndStale(pattern)) {
        return;
    }
    // A reload waits for the renders reading the files, and those may need the Python lock.
    PythonUnlockedWhileWaiting unlocked;
    reloadWrittenFiles();
}

void
NativeWrite::onSequenceRenderFinished()
{
    // Also while read back is off: what was cached while it was on no longer matches the files.
    purgeCaches();
    scheduleReadBackStatusRefresh();
}

bool
NativeWrite::rejectUnsupportedFormat(const std::string& path)
{
    if (OiioWriteSupport::isWritablePath(path)) {
        return false;
    }
    setPersistentMessage(eMessageTypeError, tr("Unsupported format: %1").arg(QString::fromStdString(path)).toStdString());

    return true;
}

void
NativeWrite::refreshOptions()
{
    KnobOutputFilePtr filename = _filename.lock();
    KnobChoicePtr compression = _compression.lock();
    KnobChoicePtr bitDepth = _bitDepth.lock();

    if (!filename || !compression || !bitDepth) {
        return;
    }
    const std::string path = filename->getValue();
    const std::string formatName = path.empty() ? std::string() : OiioWriteSupport::formatNameForWritableExtension(extensionOf(path));
    const OiioWriteSupport::FormatCaps caps = formatName.empty() ? OiioWriteSupport::FormatCaps() : OiioWriteSupport::capabilities(formatName);

    if (formatName.empty()) {
        setMenu(compression, allCompressionOptions());
        setMenu(bitDepth, bitDepthOptions(allDataTypes()));
    } else {
        setMenu(compression, compressionOptions(formatName));
        setMenu(bitDepth, bitDepthOptions(OiioWriteSupport::validDataTypes(formatName)));
    }
    const OiioWriteSupport::ParamVisibility visible = OiioWriteSupport::paramVisibility(formatName, activeID(compression));

    setSecretAndDisabled(compression, !visible.compression);
    setSecretAndDisabled(bitDepth, formatName.empty());
    setSecretAndDisabled(_quality.lock(), !visible.quality);
    setSecretAndDisabled(_dwaCompressionLevel.lock(), !visible.dwaCompressionLevel);
    setSecretAndDisabled(_zipCompressionLevel.lock(), !visible.zipCompressionLevel);
    setSecretAndDisabled(_tileSize.lock(), !visible.tileSize);
    setSecretAndDisabled(_embedProfile.lock(), !visible.embedProfile);
    setSecretAndDisabled(_pixelsPerInch.lock(), !visible.pixelsPerInch);
    setSecretAndDisabled(_partSplitting.lock(), !visible.views);
    setSecretAndDisabled(_views.lock(), !visible.views || hasViewToken(path));
    setSecretAndDisabled(_clipToRoD.lock(), !caps.displayWindow);

    const bool displayView = writesDisplayView();
    _outputSpace.setHidden(displayView);
    setSecretAndDisabled(_outputDisplay.lock(), !displayView);
    setSecretAndDisabled(_outputView.lock(), !displayView);
    setSecretAndDisabled(_outputLook.lock(), !displayView);

    refreshViewsMenu();

    KnobChoicePtr frameRange = _frameRange.lock();
    const bool manual = frameRange && frameRange->getValue() == eFrameRangeManual;
    setSecretAndDisabled(_firstFrame.lock(), !manual);
    setSecretAndDisabled(_lastFrame.lock(), !manual);
    refreshReadBackState();
}

void
NativeWrite::getFrameRange(double* first,
                           double* last)
{
    KnobChoicePtr frameRange = _frameRange.lock();
    KnobIntPtr firstFrame = _firstFrame.lock();
    KnobIntPtr lastFrame = _lastFrame.lock();
    const int choice = frameRange ? frameRange->getValue() : (int)eFrameRangeProject;

    if ((choice == eFrameRangeManual) && firstFrame && lastFrame) {
        *first = firstFrame->getValue();
        *last = lastFrame->getValue();
    } else if (choice == eFrameRangeUnion) {
        EffectInstance::getFrameRange(first, last);
    } else {
        getApp()->getFrameRange(first, last);
    }
}

bool
NativeWrite::dependsOnProjectFrameRange() const
{
    KnobChoicePtr frameRange = _frameRange.lock();
    const int choice = frameRange ? frameRange->getValue() : (int)eFrameRangeProject;

    if ((choice == eFrameRangeManual) && _firstFrame.lock() && _lastFrame.lock()) {
        return false;
    }

    return choice != eFrameRangeUnion;
}

void
NativeWrite::seedFrame(const KnobIntPtr& knob,
                       bool isFirst,
                       bool force)
{
    if (!knob || (!force && (knob->getValue() != 0))) {
        return;
    }
    double first = 0.;
    double last = 0.;
    getApp()->getFrameRange(&first, &last);
    knob->setValue((int)(isFirst ? first : last));
}

bool
NativeWrite::knobChanged(KnobI* k,
                         ValueChangedReasonEnum reason,
                         ViewSpec /*view*/,
                         double /*time*/,
                         bool /*originatedFromMainThread*/)
{
    if (reason == eValueChangedReasonTimeChanged) {
        scheduleReadBackStatusRefresh();

        return false;
    }
    const KnobBoolPtr readBack = _readBack.lock();
    if (readBack && (k == readBack.get())) {
        refreshReadBackState();
        clearPersistentMessage(false);
        if (reason != eValueChangedReasonRestoreDefault) {
            refreshStaleWrittenFiles();
        }

        return true;
    }
    const KnobButtonPtr reload = _reload.lock();
    if (reload && (k == reload.get())) {
        reloadWrittenFiles();

        return true;
    }
    KnobOutputFilePtr filename = _filename.lock();
    KnobChoicePtr compression = _compression.lock();
    KnobChoicePtr bitDepth = _bitDepth.lock();

    if (bitDepth && (k == bitDepth.get())) {
        _outputSpace.sourceChanged();

        return true;
    }
    if (_outputSpace.knobChanged(k, reason)) {
        return true;
    }
    if (filename && (k == filename.get())) {
        refreshOptions();
        refreshSublabel();
        _outputSpace.sourceChanged();
        const std::string path = filename->getValue();
        if (path.empty() || !rejectUnsupportedFormat(path)) {
            clearPersistentMessage(false);
        }
        refreshStaleWrittenFiles();

        return true;
    }
    if (compression && (k == compression.get())) {
        refreshOptions();

        return true;
    }
    KnobChoicePtr outputTransform = _outputTransform.lock();
    if (outputTransform && (k == outputTransform.get())) {
        refreshOptions();
        clearPersistentMessage(false);

        return true;
    }
    KnobChoicePtr frameRange = _frameRange.lock();
    if (frameRange && (k == frameRange.get())) {
        if (frameRange->getValue() == eFrameRangeManual) {
            seedFrame(_firstFrame.lock(), true, false);
            seedFrame(_lastFrame.lock(), false, false);
        }
        refreshOptions();

        return true;
    }
    // Resetting a knob delivers the restore reason twice; seeding from the range sets the same value both times.
    if (reason == eValueChangedReasonRestoreDefault) {
        KnobIntPtr firstFrame = _firstFrame.lock();
        KnobIntPtr lastFrame = _lastFrame.lock();
        if (firstFrame && (k == firstFrame.get())) {
            seedFrame(firstFrame, true, true);

            return true;
        }
        if (lastFrame && (k == lastFrame.get())) {
            seedFrame(lastFrame, false, true);

            return true;
        }
    }

    return false;
}

void
NativeWrite::inputFormat(double time,
                         ViewIdx view,
                         RectI* display,
                         double* par) const
{
    *display = RectI();
    *par = 1.;
    EffectInstancePtr input = getInput(0);
    if (!input) {
        return;
    }
    NodeMetadataConstPtr inputMetadata = getInputMetadataAt(0, time, view);
    if (inputMetadata) {
        *par = inputMetadata->getPixelAspectRatio(-1);
        const RectI format = inputMetadata->getOutputFormat();
        if ((format.x2 > format.x1) && (format.y2 > format.y1)) {
            *display = format;

            return;
        }
    }
    RectD rod;
    bool isProjectFormat = false;
    if (input->getRegionOfDefinition_public(input->getRenderHash(), time, RenderScale::identity, view, &rod, &isProjectFormat) == eStatusOK) {
        *display = rod.toPixelEnclosing(0u, *par);
    }
}

bool
NativeWrite::clipToRoDActive() const
{
    KnobBoolPtr clipToRoD = _clipToRoD.lock();

    return clipToRoD && !clipToRoD->getIsSecret() && clipToRoD->getValue();
}

bool
NativeWrite::resolveWindow(double time,
                           ViewIdx view,
                           Window* window) const
{
    inputFormat(time, view, &window->display, &window->par);
    window->rod = window->display.toCanonical_noClipping(0, window->par);

    EffectInstancePtr input = getInput(0);
    if (input && clipToRoDActive()) {
        bool isProjectFormat = false;
        if (input->getRegionOfDefinition_public(input->getRenderHash(), time, RenderScale::identity, view, &window->rod, &isProjectFormat) == eStatusFailed) {
            return false;
        }
        NodeMetadataConstPtr inputMetadata = input->getMetadata(time, view);
        window->par = inputMetadata ? inputMetadata->getPixelAspectRatio(-1) : 1.;
    }

    return true;
}

StatusEnum
NativeWrite::getRegionOfDefinition(U64 /*hash*/,
                                   double time,
                                   const RenderScale& /*scale*/,
                                   ViewIdx view,
                                   RectD* rod)
{
    std::string path;
    const std::shared_ptr<const OiioReadSupport::Header> header = readBackFrame(time, view, &path);
    if (header) {
        OiioReadSupport::PartChannels colour;
        const bool hasColour = OiioReadSupport::colourPartOf(*header, viewNameOf(getApp()->getProject()->getProjectViewNames(), view), &colour);
        const OIIO::ImageSpec& spec = header->subimages[hasColour ? (std::size_t)colour.subimage : 0];
        *rod = OiioReadSupport::dataWindowOf(spec).toCanonical_noClipping(0, OiioReadSupport::pixelAspectOf(spec));

        return eStatusOK;
    }
    Window window;

    if (!resolveWindow(time, view, &window)) {
        return eStatusFailed;
    }
    *rod = window.rod;

    return eStatusOK;
}

void
NativeWrite::getRegionsOfInterest(double time,
                                  const RenderScale& /*scale*/,
                                  const RectD& outputRoD,
                                  const RectD& /*renderWindow*/,
                                  ViewIdx view,
                                  RoIMap* ret)
{
    std::string path;
    if (readBackFrame(time, view, &path)) {
        return;
    }
    EffectInstancePtr input = getInput(0);

    if (input) {
        ret->insert(std::make_pair(input, outputRoD));
    }
}

StatusEnum
NativeWrite::renderReadBack(const RenderActionArgs& args,
                            const OiioReadSupport::Header& header,
                            const std::string& path)
{
    ProjectPtr project = getApp()->getProject();
    const std::string viewName = viewNameOf(project->getProjectViewNames(), args.view);
    std::vector<OiioReadSupport::FileLayer> fileLayers;
    OiioReadSupport::PartChannels colourPart;
    OiioReadSupport::fileLayers(header, &fileLayers, viewName);
    const bool hasColour = OiioReadSupport::colourPartOf(header, viewName, &colourPart);

    // The file's own tag or a file rule could name another space, but what the file holds is what this node wrote.
    OCIO_NAMESPACE::ConstCPUProcessorRcPtr toWorking;
    {
        std::string conversionError;
        if (!IoColorSpace::processor(*project, _outputSpace.space(), _outputSpace.workingSpace(), _outputSpace.contextVariables(args.time), &toWorking, &conversionError)) {
            setPersistentMessage(eMessageTypeError, conversionError);

            return eStatusFailed;
        }
    }

    const int nThreads = appPTR->getNCPUsAvailableForEffect();
    RenderCancellation cancel(this);
    std::atomic<bool> failed(false);
    std::mutex errorMutex;
    std::string error;
    const unsigned int level = args.mappedScale.toMipmapLevel();

    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        const ImagePtr& image = it->second;
        if (!image) {
            continue;
        }
        if (image->getBitDepth() != eImageBitDepthFloat) {
            return eStatusFailed;
        }
        const int nComps = (int)image->getComponentsCount();

        RectI dataWindow;
        int subimage = 0;
        std::vector<int> fileChannels((std::size_t)nComps, -1);
        if (it->first.isColorLayer()) {
            if (hasColour) {
                subimage = colourPart.subimage;
                dataWindow = OiioReadSupport::dataWindowOf(header.subimages[(std::size_t)subimage]);
                const OiioReadSupport::ColourChannels colour = OiioReadSupport::ColourChannels::of(colourPart.names, colourPart.index);
                for (int c = 0; c < nComps; ++c) {
                    fileChannels[(std::size_t)c] = colour.fileChannelForComponent(nComps, c);
                }
            }
        } else {
            const std::vector<std::string>& wanted = image->getComponents().getChannels();
            for (std::vector<OiioReadSupport::FileLayer>::const_iterator layer = fileLayers.begin(); layer != fileLayers.end(); ++layer) {
                if (layer->desc.getLayerID() != it->first.getLayerID()) {
                    continue;
                }
                subimage = layer->subimage;
                dataWindow = OiioReadSupport::dataWindowOf(header.subimages[(std::size_t)subimage]);
                const std::vector<std::string>& present = layer->desc.getChannels();
                for (int c = 0; c < nComps && (std::size_t)c < wanted.size(); ++c) {
                    const std::vector<std::string>::const_iterator found = std::find(present.begin(), present.end(), wanted[(std::size_t)c]);
                    if (found != present.end()) {
                        fileChannels[(std::size_t)c] = layer->channels[(std::size_t)(found - present.begin())];
                    }
                }
                break;
            }
        }

        // At a coarser level the rows behind the window are decoded at full size, then reduced.
        ImagePtr full;
        const RectI fullRect = args.roi.upscalePowerOfTwo(level).intersect(dataWindow);
        Image* target = image.get();
        if (level > 0 && !fullRect.isNull()) {
            full = std::make_shared<Image>(image->getComponents(), image->getRoD(), fullRect, 0, image->getPixelAspectRatio(), eImageBitDepthFloat, image->getFieldingOrder(), false);
            target = full.get();
        }
        if (level > 0 || fullRect != args.roi) {
            Image::WriteAccess outAccess(image.get());
            for (int y = args.roi.y1; y < args.roi.y2; ++y) {
                std::fill_n((float*)outAccess.pixelAt(args.roi.x1, y), (std::size_t)args.roi.width() * nComps, 0.f);
            }
        }
        if (fullRect.isNull()) {
            continue;
        }

        ReadBackPlane plane;
        plane.target = target;
        plane.rect = fullRect;
        plane.path = path;
        plane.subimage = subimage;
        plane.fileChannels = fileChannels;
        if (it->first.isColorLayer() && (nComps == 3 || nComps == 4)) {
            plane.toWorking = toWorking;
        }
        const int rowsPerBand = std::max(1, kMinBandPixels / fullRect.width());
        const int nBands = (fullRect.height() + rowsPerBand - 1) / rowsPerBand;
        {
            Image::WriteAccess access(target);
            const std::function<void(int)> renderBand = [&](int band) {
                if (cancel.check() || failed.load()) {
                    return;
                }
                const int y1 = fullRect.y1 + band * rowsPerBand;
                const int y2 = std::min(y1 + rowsPerBand, fullRect.y2);
                std::string bandError;
                if (!decodeReadBackBand(plane, access, nComps, y1, y2, &bandError)) {
                    std::lock_guard<std::mutex> lock(errorMutex);
                    if (!failed.exchange(true)) {
                        error = bandError;
                    }
                }
            };
            parallelForCancellable(nBands, nThreads, cancel, renderBand);
        }
        if (failed.load()) {
            setPersistentMessage(eMessageTypeError, error.empty() ? tr("Could not read %1").arg(QString::fromStdString(path)).toStdString() : error);

            return eStatusFailed;
        }
        if (full && !cancel.check()) {
            full->downscaleMipmap(image->getRoD(), fullRect, 0, level, false, image.get());
        }
    }
    clearPersistentMessage(false);

    return eStatusOK;
}

bool
NativeWrite::shouldCacheOutput(bool isFrameVaryingOrAnimated,
                               double time,
                               ViewIdx view,
                               int visitsCount) const
{
    if (isRenderingOwnSequence()) {
        return false;
    }

    return EffectInstance::shouldCacheOutput(isFrameVaryingOrAnimated, time, view, visitsCount);
}

std::unique_ptr<OiioWriteSupport::WriteScratch>
NativeWrite::takeWriteScratch()
{
    {
        std::lock_guard<std::mutex> lock(_writeScratchMutex);
        if (!_writeScratch.empty()) {
            std::unique_ptr<OiioWriteSupport::WriteScratch> scratch = std::move(_writeScratch.back());
            _writeScratch.pop_back();

            return scratch;
        }
    }

    return std::unique_ptr<OiioWriteSupport::WriteScratch>(new OiioWriteSupport::WriteScratch);
}

void
NativeWrite::returnWriteScratch(std::unique_ptr<OiioWriteSupport::WriteScratch> scratch)
{
    std::lock_guard<std::mutex> lock(_writeScratchMutex);
    _writeScratch.push_back(std::move(scratch));
}

StatusEnum
NativeWrite::render(const RenderActionArgs& args)
{
    const utilityProfile::Span timed("write_render", [this]() { return getScriptName_mt_safe(); });
    {
        std::string path;
        const std::shared_ptr<const OiioReadSupport::Header> header = readBackFrame(args.time, args.view, &path);
        if (header) {
            return renderReadBack(args, *header, path);
        }
    }
    // Taken before any knob is read, so that an edit made while the frame is written leaves the
    // file not matching.
    const U64 outputHash = getOutputContentHash();
    std::vector<ResolvedLayer> selected;
    const bool hasLayerKnob = getNode()->resolveLayerKnob(args.time, args.view, &selected);
    KnobOutputFilePtr filename = _filename.lock();
    KnobBoolPtr overwrite = _overwrite.lock();
    if (!filename || !overwrite) {
        return eStatusFailed;
    }
    // Planned from every plane the input offers, not only those asked of this render, so that a
    // layer the format cannot hold is still named in the warning about it.
    const std::vector<ImageLayerDesc> candidates = inputPlanes(args.time, args.view);
    const FilePlan plan = planFile(candidates, selected, hasLayerKnob, outputCaps(filename->getValue()));
    const bool writing = isRenderingOwnSequence();

    std::vector<int> outputPlanes;
    std::vector<bool> fetched(plan.planes.size(), writing);
    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        const int p = plannedPlaneOf(plan, it->first);
        outputPlanes.push_back(p);
        if (p >= 0) {
            fetched[(std::size_t)p] = true;
        }
    }

    struct PlaneCopy {
        ImagePtr source;
        RectI sourceBounds;
        std::vector<int> srcChannels;
    };

    // Fetched before any image is locked: fetching renders upstream, which may write into a
    // cached image this render would otherwise already hold a read lock on. A plane is fetched as
    // the input's whole layer, which the input produces, even when the file gets only some of it.
    const auto fetchPlanes = [&](ViewIdx view) {
        const utilityProfile::Span fetchTimed("write_fetch");
        std::vector<PlaneCopy> planes(plan.planes.size());
        for (std::size_t p = 0; p < plan.planes.size(); ++p) {
            if (!fetched[p]) {
                continue;
            }
            PlaneCopy& copy = planes[p];
            const ImageLayerDesc& plane = candidates[(std::size_t)plan.planes[p]];
            RectI inputRoI;

            copy.source = getImage(0, args.time, args.mappedScale, view, NULL, &plane, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &inputRoI);
            copy.srcChannels.assign((std::size_t)plane.getNumComponents(), -1);
            if (copy.source) {
                copy.sourceBounds = copy.source->getBounds();
                const int nAvailable = (int)copy.source->getComponentsCount();
                for (int c = 0; (c < plane.getNumComponents()) && (c < nAvailable); ++c) {
                    copy.srcChannels[(std::size_t)c] = c;
                }
            }
        }

        return planes;
    };
    const std::vector<PlaneCopy> copies = fetchPlanes(args.view);

    // A pull's output is what the file of this frame holds. A render to disk at full scale does
    // not fill it: nothing reads that output, and shouldCacheOutput() keeps it out of the cache.
    const auto copyOutput = [&]() {
        const utilityProfile::Span copyTimed("write_copy_output");
        std::vector<int>::const_iterator planned = outputPlanes.begin();
        for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it, ++planned) {
            const ImagePtr& outImage = it->second;
            if (!outImage) {
                continue;
            }
            std::vector<int> channels((std::size_t)outImage->getComponentsCount(), -1);
            ImagePtr source;
            RectI sourceBounds;
            if (*planned >= 0) {
                const std::size_t p = (std::size_t)*planned;
                const PlaneCopy& copy = copies[p];
                const std::vector<int>& inFile = plan.channels[p].source;
                source = copy.source;
                sourceBounds = copy.sourceBounds;
                // The colour plane keeps its layout with the unwritten channels black; any other
                // plane is the written channels alone, in file order.
                const bool colour = it->first.isColorLayer();
                for (std::size_t i = 0; i < inFile.size(); ++i) {
                    const std::size_t c = (std::size_t)inFile[i];
                    const std::size_t dst = colour ? c : i;
                    if ((dst < channels.size()) && (c < copy.srcChannels.size())) {
                        channels[dst] = copy.srcChannels[c];
                    }
                }
            }
            const StatusEnum stat = copyPlane(*this, source, sourceBounds, channels, outImage, args.roi);
            if ((stat != eStatusOK) || aborted()) {
                return stat;
            }
        }

        return eStatusOK;
    };

    // Only a render to disk writes the file; a viewer or a node downstream pulling this frame
    // must never touch the disk.
    if (!writing) {
        return copyOutput();
    }

    const std::vector<ViewIdx> written = viewsToWrite(args.view);
    std::vector<std::vector<PlaneCopy>> viewCopies;
    for (std::size_t v = 0; v < written.size(); ++v) {
        viewCopies.push_back(written[v] == args.view ? copies : fetchPlanes(written[v]));
    }

    const std::string path = filename->generateFileNameAtTime((SequenceTime)std::floor(args.time + 0.5), args.view).toStdString();
    if (path.empty()) {
        setPersistentMessage(eMessageTypeError, tr("No output file is set").toStdString());

        return eStatusFailed;
    }
    if (rejectUnsupportedFormat(path)) {
        return eStatusFailed;
    }
    if (!getInput(0)) {
        setPersistentMessage(eMessageTypeError, tr("The Write has no input, so it has no format to write").toStdString());

        return eStatusFailed;
    }

    bool exists = false;
    if (!overwrite->getValue()) {
        std::error_code ec;
        exists = std::filesystem::exists(std::filesystem::path(path), ec);
    }

    const std::string ext = extensionOf(path);
    const std::string formatName = OiioWriteSupport::formatNameForWritableExtension(ext);
    const OiioWriteSupport::FormatCaps caps = OiioWriteSupport::capabilities(formatName);

    const bool warnDropped = !plan.dropped.empty();
    const std::string droppedNames = droppedLayerNames(plan);

    RenderCancellation cancel(this);
    bool wrote = false;
    std::string writeError;
    std::string profileWarning;
    if (!exists && !plan.planes.empty() && !written.empty()) {
        Window window;
        if (!resolveWindow(args.time, args.view, &window)) {
            return eStatusFailed;
        }
        const RectI dataWindow = window.rod.toPixelEnclosing(0u, window.par);
        if ((dataWindow.width() <= 0) || (dataWindow.height() <= 0)) {
            setPersistentMessage(eMessageTypeError, tr("There is nothing to write: the region to write is empty").toStdString());

            return eStatusFailed;
        }

        std::vector<std::string> names;
        for (std::size_t p = 0; p < plan.channels.size(); ++p) {
            names.insert(names.end(), plan.channels[p].names.begin(), plan.channels[p].names.end());
        }

        KnobChoicePtr compression = _compression.lock();
        const OiioWriteSupport::DataType type = resolveDataType(_bitDepth.lock(), formatName, ext);

        OiioWriteSupport::WritePart part;
        OIIO::ImageSpec& spec = part.spec;
        spec = OIIO::ImageSpec(dataWindow.width(), dataWindow.height(), (int)names.size(), OiioWriteSupport::dataTypeOiio(type));
        spec.channelnames = names;
        spec.alpha_channel = -1;
        spec.z_channel = -1;
        spec.attribute("oiio:BitsPerSample", OiioWriteSupport::dataTypeBitsPerSample(type));
        // Without this OIIO divides RGB by alpha on the way out for the formats it treats as
        // unassociated, and the buffer must be written as it is.
        spec.attribute("oiio:UnassociatedAlpha", 1);
        OCIO_NAMESPACE::ConstCPUProcessorRcPtr toOutput;
        {
            const utilityProfile::Span processorTimed("write_colour_processor");
            std::string conversionError;
            std::string tag;
            if (!outputProcessor(args.time, &toOutput, &tag, &conversionError)) {
                setPersistentMessage(eMessageTypeError, conversionError);

                return eStatusFailed;
            }
            if (!tag.empty()) {
                spec.attribute("oiio:ColorSpace", tag);
            }
        }
        if (window.par != 1.) {
            spec.attribute("PixelAspectRatio", knobValueAsFloat(window.par));
        }
        if (caps.displayWindow) {
            spec.x = dataWindow.x1;
            spec.y = window.display.y2 - dataWindow.y2;
            spec.full_x = window.display.x1;
            spec.full_y = window.display.y1;
            spec.full_width = window.display.width();
            spec.full_height = window.display.height();
        }

        const KnobChoicePtr metadataKnob = _metadata.lock();
        const std::string metadataID = metadataKnob ? activeID(metadataKnob) : std::string(kNatronWriteMetadataAllExceptInput);
        if (metadataID != kNatronWriteMetadataNone) {
            OiioWriteSupport::WriteMetadataMode mode = OiioWriteSupport::WriteMetadataMode::AllExceptInput;
            if (metadataID == kNatronWriteMetadataDefault) {
                mode = OiioWriteSupport::WriteMetadataMode::Default;
            } else if (metadataID == kNatronWriteMetadataAll) {
                mode = OiioWriteSupport::WriteMetadataMode::All;
            }
            const utilityProfile::Span metadataTimed("write_metadata");
            OiioWriteSupport::applyMetadata(spec, getUpstreamMetadata(args.time, args.view), formatName, mode);
        }
        if (formatName == "openexr") {
            spec.attribute(kNatronWriteOutputHashAttribute, outputHashText(outputHash));
        }
        // After the metadata, so the source's profile never survives and a set pixelsPerInch replaces
        // its resolution.
        OiioWriteSupport::removeProfile(spec);
        EmbeddedProfile embedded;
        if (OiioWriteSupport::takesProfile(formatName)) {
            const KnobIntPtr pixelsPerInch = _pixelsPerInch.lock();
            const int ppi = pixelsPerInch ? pixelsPerInch->getValue() : 0;
            if (ppi > 0) {
                OiioWriteSupport::setPixelsPerInch(spec, ppi);
            }
            embedded = embeddedProfile();
        }

        const std::string compressionID = activeID(compression);
        const OiioWriteSupport::ParamVisibility visible = OiioWriteSupport::paramVisibility(formatName, compressionID);
        std::string compressionName = (compressionID == kNatronWriteCompressionDefault) ? std::string() : compressionID;
        if (compressionName.empty() && visible.quality && (formatName == "jpeg" || formatName == "webp" || formatName == "heic" || formatName == "avif")) {
            compressionName = formatName;
        }
        if (visible.quality) {
            KnobIntPtr quality = _quality.lock();
            const int value = quality ? quality->getValue() : 100;
            if (compressionName.empty()) {
                spec.attribute("CompressionQuality", value);
            } else {
                compressionName += ':' + std::to_string(value);
            }
        } else if (visible.dwaCompressionLevel) {
            KnobDoublePtr dwa = _dwaCompressionLevel.lock();
            compressionName += ':' + std::to_string((int)(dwa ? dwa->getValue() : 45.));
        } else if (visible.zipCompressionLevel) {
            KnobIntPtr zip = _zipCompressionLevel.lock();
            compressionName += ':' + std::to_string(zip ? zip->getValue() : 4);
        }
        if (!compressionName.empty()) {
            spec.attribute("compression", compressionName);
        }
        if (visible.tileSize) {
            KnobChoicePtr tileSize = _tileSize.lock();
            const int tile = tileSize ? std::atoi(activeID(tileSize).c_str()) : 0;
            if (tile > 0) {
                spec.tile_width = std::min(tile, spec.width);
                spec.tile_height = std::min(tile, spec.height);
                spec.tile_depth = 1;
            }
        }

        std::vector<std::unique_ptr<Image::ReadAccess>> accesses;
        std::vector<ViewPlanes> viewPlanes;
        const std::vector<std::string> projectViews = getApp()->getProject()->getProjectViewNames();
        for (std::size_t v = 0; v < written.size(); ++v) {
            ViewPlanes planes;
            planes.view = ((std::size_t)written[v].value() < projectViews.size()) ? projectViews[(std::size_t)written[v].value()] : std::string();
            for (std::size_t p = 0; p < plan.planes.size(); ++p) {
                const PlaneCopy& copy = viewCopies[v][p];
                accesses.push_back(std::unique_ptr<Image::ReadAccess>(new Image::ReadAccess(copy.source.get())));
                ViewPlane plane;
                FrameSource& frame = plane.frame;
                frame.access = copy.source ? accesses.back().get() : NULL;
                frame.depth = copy.source ? copy.source->getBitDepth() : eImageBitDepthFloat;
                frame.bounds = copy.source ? copy.sourceBounds : RectI();
                frame.nComps = copy.source ? (int)copy.source->getComponentsCount() : 0;
                frame.window = dataWindow;
                frame.outOffset = 0;
                frame.outStride = 0;
                frame.colour = false;
                for (std::size_t i = 0; i < plan.channels[p].source.size(); ++i) {
                    const std::size_t c = (std::size_t)plan.channels[p].source[i];
                    frame.channels.push_back(c < copy.srcChannels.size() ? copy.srcChannels[c] : -1);
                }
                plane.names = plan.channels[p].names;
                const ImageLayerDesc& layer = plan.outputs[p];
                frame.colour = layer.isColorLayer();
                plane.label = layer.isColorLayer() ? std::string(kNatronColorLayerID) : layer.getLayerID();
                planes.planes.push_back(plane);
            }
            viewPlanes.push_back(planes);
        }

        PartSplitEnum split = ePartSplitSingle;
        if (visible.views) {
            const std::string splitID = activeID(_partSplitting.lock());
            split = splitID == kNatronWritePartSplittingViewsLayers ? ePartSplitViewsLayers : (splitID == kNatronWritePartSplittingViews ? ePartSplitViews : ePartSplitSingle);
        }
        PartLayout layout = layoutParts(spec, viewPlanes, split);
        for (std::size_t part = 0; part < layout.parts.size(); ++part) {
            const std::vector<FrameSource>& frames = layout.frames[part];
            const bool hasColour = std::any_of(frames.begin(), frames.end(), [](const FrameSource& frame) { return frame.colour; });
            if (!hasColour) {
                continue;
            }
            if (embedded.profile) {
                std::string profileError;
                if (!OiioWriteSupport::embedProfile(layout.parts[part].spec, formatName, embedded.profile->bytes(), embedded.sRGB, &profileError)) {
                    setPersistentMessage(eMessageTypeError, profileError);

                    return eStatusFailed;
                }
            } else if (!embedded.warning.empty()) {
                profileWarning = embedded.warning;
            }
        }

        const int nThreads = appPTR->getNCPUsAvailableForEffect();
        const int rowsPerChunk = std::max(1, kMinBandPixels / std::max(1, spec.width));
        std::atomic<bool> conversionFailed(false);
        std::string rowError;
        std::mutex rowErrorMutex;
        const OiioWriteSupport::RowSource rowSource = [&](int part, int rowBegin, int rowEnd, float* band, OIIO::stride_t rowStride) {
            const std::vector<FrameSource>& frames = layout.frames[(std::size_t)part];
            const std::size_t rowFloats = (std::size_t)spec.width * (std::size_t)layout.parts[(std::size_t)part].spec.nchannels;
            const int count = rowEnd - rowBegin;
            const int chunks = (count + rowsPerChunk - 1) / rowsPerChunk;
            const std::function<void(int)> body = [&](int chunk) {
                const int first = rowBegin + chunk * rowsPerChunk;
                const int last = std::min(rowEnd, first + rowsPerChunk);
                std::vector<float> scratch;
                for (int r = first; r < last; ++r) {
                    float* out = (float*)((char*)band + (std::ptrdiff_t)(r - rowBegin) * (std::ptrdiff_t)rowStride);
                    std::fill(out, out + rowFloats, 0.f);
                    for (std::size_t f = 0; f < frames.size(); ++f) {
                        if (frames[f].access) {
                            convertFileRow(frames[f], r, out);
                            if (toOutput && frames[f].colour) {
                                std::string error;
                                if (!convertColourRow(frames[f], r, *toOutput, scratch, out, &error)) {
                                    std::lock_guard<std::mutex> lock(rowErrorMutex);
                                    rowError = error;
                                    conversionFailed = true;

                                    return;
                                }
                            }
                        }
                    }
                    if (((r - first) % 8 == 0) && cancel.check()) {
                        return;
                    }
                }
            };
            {
                // The colour transform runs row by row inside the conversion, so it is told apart by name only.
                const utilityProfile::Span convertTimed(toOutput ? "write_convert_colour" : "write_convert");

                parallelForCancellable(chunks, nThreads, cancel, body);
            }

            return !cancel.check() && !conversionFailed;
        };

        std::unique_ptr<OiioWriteSupport::WriteScratch> scratch = takeWriteScratch();
        wrote = OiioWriteSupport::writeFile(path, layout.parts, rowSource, [&]() { return cancel.check(); }, &writeError, OiioWriteSupport::kDefaultBandBytes, scratch.get());
        returnWriteScratch(std::move(scratch));
        if (conversionFailed) {
            setPersistentMessage(eMessageTypeError, rowError);

            return eStatusFailed;
        }
        if (!wrote && !cancel.check()) {
            setPersistentMessage(eMessageTypeError, writeError.empty() ? tr("Could not write %1").arg(QString::fromStdString(path)).toStdString() : writeError);

            return eStatusFailed;
        }
    }

    // At a coarser level the engine downscales the output after this action, so it must hold the
    // frame; at full scale nothing reads it, and shouldCacheOutput() keeps it out of the cache.
    if (!(args.originalScale == RenderScale::identity)) {
        const StatusEnum stat = copyOutput();
        if ((stat != eStatusOK) || aborted()) {
            return stat;
        }
    } else if (aborted()) {
        return eStatusOK;
    }
    std::vector<std::string> warnings;
    if (wrote && warnDropped) {
        warnings.push_back(tr("%1 cannot hold more than four channels: only the colour was written, not %2").arg(QString::fromStdString(formatName), QString::fromStdString(droppedNames)).toStdString());
    }
    if (wrote && !profileWarning.empty()) {
        warnings.push_back(profileWarning);
    }
    if (!warnings.empty()) {
        std::string text;
        for (const std::string& warning : warnings) {
            text += (text.empty() ? std::string() : std::string("\n")) + warning;
        }
        setPersistentMessage(eMessageTypeWarning, text);
    } else if (wrote || exists) {
        clearPersistentMessage(false);
    }

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
