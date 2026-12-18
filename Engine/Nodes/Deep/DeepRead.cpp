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

#include "DeepRead.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <string>
#include <vector>

#include <OpenImageIO/deepdata.h>
#include <OpenImageIO/imageio.h>

#include <QString>

#include "Engine/DeepImage.h"
#include "Engine/DeepLayers.h"
#include "Engine/FileSystemModel.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

namespace {
// OpenEXR's deep documentation names the back of a volumetric sample "ZBack", which is what
// DeepImage calls it too, but files written by other tools spell it "Zback".
bool
isZBackChannelName(const std::string& name)
{
    return (name == "ZBack") || (name == "Zback");
}
} // anonymous namespace

const NodeSpec*
DeepRead::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
DeepRead::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));
    KnobFilePtr filename = createKnob<KnobFile>(tr("File"));

    filename->setName("filename");
    filename->setAsInputImage();
    filename->setHintToolTip(tr("The deep EXR file to read."));
    filename->setIsMetadataSlave(true);
    page->addKnob(filename);
    _filename = filename;

    _timeDomain.create(this, page);
    _timeDomain.refreshKnobState();
}

void
DeepRead::onKnobsLoaded()
{
    _timeDomain.refreshKnobState();
}

bool
DeepRead::knobChanged(KnobI* k,
                      ValueChangedReasonEnum reason,
                      ViewSpec /*view*/,
                      double /*time*/,
                      bool /*originatedFromMainThread*/)
{
    KnobFilePtr filename = _filename.lock();

    if (filename && (k == filename.get())) {
        if (reason != eValueChangedReasonTimeChanged) {
            invalidateFrameListing();
            // The host only fills the original range in for the nodes it treats as readers.
            NodePtr node = getNode();
            if (node) {
                node->computeFrameRangeForReader(filename.get());
            }
        }

        return false;
    }

    return _timeDomain.knobChanged(k, reason);
}

std::shared_ptr<const DeepRead::FrameListing>
DeepRead::frameListing(double time) const
{
    KnobFilePtr filename = _filename.lock();
    const std::string pattern = filename ? filename->getResolvedPathAt(time, ViewIdx(0)) : std::string();
    {
        std::lock_guard<std::mutex> lock(_listingMutex);
        if (_listing && (_listing->pattern == pattern)) {
            return _listing;
        }
    }

    std::shared_ptr<FrameListing> listing = std::make_shared<FrameListing>();
    listing->pattern = pattern;
    if (!pattern.empty()) {
        std::map<int, std::map<int, std::string>> sequence;
        FileSystemModel::filesListFromPattern(pattern, &sequence);
        // SequenceParsing files the matches of a pattern without a frame number under frame -1, and
        // a frame number it parses has no sign.
        if (!sequence.empty() && (sequence.begin()->first >= 0)) {
            listing->singleImage = false;
            for (std::map<int, std::map<int, std::string>>::const_iterator it = sequence.begin(); it != sequence.end(); ++it) {
                listing->frames.insert(listing->frames.end(), it->first);
            }
        }
    }

    std::lock_guard<std::mutex> lock(_listingMutex);
    _listing = listing;

    return listing;
}

void
DeepRead::invalidateFrameListing()
{
    std::lock_guard<std::mutex> lock(_listingMutex);
    _listing.reset();
}

DeepRead::Source
DeepRead::sourceAt(double time,
                   ViewIdx view) const
{
    Source source;
    KnobFilePtr filename = _filename.lock();

    if (!filename || filename->getValue().empty()) {
        return source;
    }

    const std::shared_ptr<const FrameListing> listing = frameListing(time);
    const ReadTimeDomain::Settings settings = _timeDomain.settingsAt(time);
    const ReadTimeDomain::Result result = listing->singleImage ? ReadTimeDomain::resolveStill(time, settings) : ReadTimeDomain::resolve(time, settings, listing->frames);

    source.kind = result.kind;
    source.message = result.message;
    int frame = result.frame;
    if (result.kind != ReadTimeDomain::Result::eFile) {
        const std::set<int>::const_iterator first = listing->frames.lower_bound(settings.firstFrame);
        frame = (first != listing->frames.end()) ? *first : settings.firstFrame;
    }
    source.path = filename->getFileName(frame, view);

    return source;
}

void
DeepRead::getFrameRange(double* first,
                        double* last)
{
    KnobFilePtr filename = _filename.lock();

    if (!filename || filename->getValue().empty()) {
        *first = std::numeric_limits<int>::min();
        *last = std::numeric_limits<int>::max();

        return;
    }
    const ReadTimeDomain::FrameRange range = ReadTimeDomain::outputRange(_timeDomain.settingsAt(0.));
    *first = range.min;
    *last = range.max;
}

StatusEnum
DeepRead::getRegionOfDefinition(U64 /*hash*/,
                                double time,
                                const RenderScale& /*scale*/,
                                ViewIdx view,
                                RectD* rod)
{
    const Source source = sourceAt(time, view);
    const std::string& filename = source.path;

    if (filename.empty()) {
        setPersistentMessage(eMessageTypeError, tr("No deep file to read.").toStdString());

        return eStatusFailed;
    }
    if (source.kind == ReadTimeDomain::Result::eError) {
        setPersistentMessage(eMessageTypeError, source.message);

        return eStatusFailed;
    }

    OIIO::ImageInput::unique_ptr input = OIIO::ImageInput::open(filename);
    if (!input) {
        setPersistentMessage(eMessageTypeError, OIIO::geterror());

        return eStatusFailed;
    }

    const OIIO::ImageSpec& spec = input->spec();
    if (!spec.deep) {
        setPersistentMessage(eMessageTypeError, tr("%1 does not hold deep data.").arg(QString::fromUtf8(filename.c_str())).toStdString());

        return eStatusFailed;
    }

    // EXR's rows run downwards from the top of the display window while Natron's run upwards
    // from its bottom, so the data window is mirrored within the display window.
    rod->x1 = spec.x;
    rod->x2 = spec.x + spec.width;
    rod->y1 = spec.full_y + spec.full_height - (spec.y + spec.height);
    rod->y2 = spec.full_y + spec.full_height - spec.y;

    clearPersistentMessage(false);

    return eStatusOK;
}

static bool
isFrameSequencePattern(const std::string& pattern)
{
    if (pattern.find('#') != std::string::npos) {
        return true;
    }
    for (std::size_t i = pattern.find('%'); i != std::string::npos; i = pattern.find('%', i + 1)) {
        std::size_t j = i + 1;
        while (j < pattern.size() && pattern[j] >= '0' && pattern[j] <= '9') {
            ++j;
        }
        if (j < pattern.size() && pattern[j] == 'd') {
            return true;
        }
    }

    return false;
}

StatusEnum
DeepRead::getPreferredMetadataAt(double time,
                                 ViewIdx view,
                                 NodeMetadata& metadata)
{
    // Each frame and view of a sequence is its own file, with its own display window.
    const std::string filename = sourceAt(time, view).path;

    if (filename.empty()) {
        return eStatusFailed;
    }

    OIIO::ImageInput::unique_ptr input = OIIO::ImageInput::open(filename);
    if (!input) {
        return eStatusFailed;
    }

    const OIIO::ImageSpec& spec = input->spec();
    if (!spec.deep) {
        return eStatusFailed;
    }

    // OpenFX formats must start at (0, 0) (see ReadOIIO::getFrameBounds's specFormat), so a
    // positive display-window origin only ever widens the format rather than offsetting it.
    // full_y drops out entirely: mirroring the display window within itself top-to-bottom, the
    // same way the data window is mirrored into the RoD above, always lands it at [0, full_height).
    const RectI format(0, 0, spec.full_x + spec.full_width, spec.full_height);
    metadata.setOutputFormat(format);

    // The render cache keys on time only for frame-varying nodes; without this every frame of a
    // sequence would be served frame 1's samples.
    // A still is black or an error outside its range under those settings.
    KnobFilePtr filenameKnob = _filename.lock();
    const ReadTimeDomain::Settings settings = _timeDomain.settingsAt(time);
    const auto changesOutside = [](ReadTimeDomain::BeforeAfter mode) {
        return (mode == ReadTimeDomain::eBeforeAfterBlack) || (mode == ReadTimeDomain::eBeforeAfterError);
    };
    metadata.setIsFrameVarying(filenameKnob && (isFrameSequencePattern(filenameKnob->getValue()) || changesOutside(settings.before) || changesOutside(settings.after)));

    return eStatusOK;
}

void
DeepRead::getDeepLayers(double time,
                        ViewIdx view,
                        std::list<ImageLayerDesc>* layers)
{
    layers->clear();

    const std::string filename = sourceAt(time, view).path;
    if (filename.empty()) {
        return;
    }

    {
        std::lock_guard<std::mutex> locker(_layersMemoMutex);
        if (_layersMemoValid && (filename == _layersMemoFilename)) {
            *layers = _layersMemo;

            return;
        }
    }

    OIIO::ImageInput::unique_ptr input = OIIO::ImageInput::open(filename);
    if (!input || !input->spec().deep) {
        return;
    }

    DeepLayers::groupDeepChannels(input->spec().channelnames, layers);

    std::lock_guard<std::mutex> locker(_layersMemoMutex);
    _layersMemoFilename = filename;
    _layersMemoValid = true;
    _layersMemo = *layers;
}

void
DeepRead::purgeCaches()
{
    {
        std::lock_guard<std::mutex> locker(_layersMemoMutex);
        _layersMemoValid = false;
        _layersMemo.clear();
    }
    invalidateFrameListing();
}

StatusEnum
DeepRead::renderDeep(const DeepRenderActionArgs& args)
{
    const Source source = sourceAt(args.time, args.view);
    const std::string& filename = source.path;

    if (filename.empty()) {
        setPersistentMessage(eMessageTypeError, tr("No deep file to read.").toStdString());

        return eStatusFailed;
    }
    if (source.kind == ReadTimeDomain::Result::eError) {
        setPersistentMessage(eMessageTypeError, source.message);

        return eStatusFailed;
    }
    const bool black = source.kind == ReadTimeDomain::Result::eBlack;

    OIIO::ImageInput::unique_ptr input = OIIO::ImageInput::open(filename);
    if (!input) {
        setPersistentMessage(eMessageTypeError, OIIO::geterror());

        return eStatusFailed;
    }

    const OIIO::ImageSpec& spec = input->spec();
    if (!spec.deep) {
        setPersistentMessage(eMessageTypeError, tr("%1 does not hold deep data.").arg(QString::fromUtf8(filename.c_str())).toStdString());

        return eStatusFailed;
    }

    const int dataX = spec.x;
    const int dataY = spec.y;
    const int dataWidth = spec.width;
    const int dataHeight = spec.height;
    const int displayTop = spec.full_y + spec.full_height;

    // A black frame has no samples but the channels of the sequence, so that the layers reported
    // for it hold.
    OIIO::DeepData deepData;
    if (black) {
        deepData.init(spec);
    } else if (!input->read_native_deep_image(0, 0, deepData)) {
        setPersistentMessage(eMessageTypeError, input->geterror());

        return eStatusFailed;
    }
    input->close();

    std::vector<std::string> channelNames;
    std::vector<int> fileChannels;
    int zChannel = -1;
    int zBackChannel = -1;
    for (int c = 0; c < deepData.channels(); ++c) {
        const std::string name(deepData.channelname(c));

        if (name == "Z") {
            zChannel = c;
        } else if (isZBackChannelName(name)) {
            zBackChannel = c;
        } else {
            channelNames.push_back(name);
            fileChannels.push_back(c);
        }
    }

    if (channelNames.empty()) {
        setPersistentMessage(eMessageTypeError, tr("%1 has no channels besides Z and ZBack.").arg(QString::fromUtf8(filename.c_str())).toStdString());

        return eStatusFailed;
    }

    // A file with no alpha can't be given a structural one: its samples carry no coverage.
    if (std::find(channelNames.begin(), channelNames.end(), "A") == channelNames.end()) {
        setPersistentMessage(eMessageTypeError, tr("%1 has no alpha (A) channel; deep data needs one.").arg(QString::fromUtf8(filename.c_str())).toStdString());

        return eStatusFailed;
    }

    int alphaChannelIndex = 0;
    for (std::size_t c = 0; c < channelNames.size(); ++c) {
        if (channelNames[c] == "A") {
            alphaChannelIndex = (int)c;
            break;
        }
    }

    // The pixel of deepData holding Natron's (x, y), or -1 when that pixel is outside the file's
    // data window -- which the output's bounds can reach, since they follow the render window.
    // (x, y) is at the requested mipmap level; the file is only ever full resolution, and a
    // reduced-resolution pixel carries the sample list of the first full-resolution pixel of the
    // block it covers. Averaging deep samples across pixels has no single right answer, and a
    // proxy is a preview.
    const unsigned int mipmapLevel = args.mipmapLevel;
    const auto filePixelIndex = [dataX, dataY, dataWidth, dataHeight, displayTop, mipmapLevel](int x, int y) -> int {
        const int fileX = (x << mipmapLevel) - dataX;
        const int fileY = displayTop - 1 - (y << mipmapLevel) - dataY;

        if ((fileX < 0) || (fileX >= dataWidth) || (fileY < 0) || (fileY >= dataHeight)) {
            return -1;
        }

        return (fileY * dataWidth) + fileX;
    };

    clearPersistentMessage(false);

    // Samples are transported in the order the file stores them, so tidiness is whatever the
    // file's author left behind: not this node's to claim.
    return renderDeepTwoPass(args, channelNames, alphaChannelIndex, [&deepData, &filePixelIndex, black](int x, int y) -> U32 {
        const int pixel = filePixelIndex(x, y);

        return (black || (pixel < 0)) ? 0 : (U32)deepData.samples(pixel); }, [&deepData, &filePixelIndex, &fileChannels, zChannel, zBackChannel](int x, int y, const MutableDeepPixelView& out) {
        const int pixel = filePixelIndex(x, y);

        if (pixel < 0) {
            return;
        }
        for (int s = 0; s < out.numSamples; ++s) {
            out.z[s] = (zChannel < 0) ? 0.f : deepData.deep_value(pixel, zChannel, s);
            // The deep spec reads a sample with no ZBack as a point sample, i.e. one whose back
            // is its front; a zero left here would instead read as a sample extending backwards.
            out.zback[s] = (zBackChannel < 0) ? out.z[s] : deepData.deep_value(pixel, zBackChannel, s);
            for (int c = 0; c < out.numChannels; ++c) {
                out.channels[c][s] = deepData.deep_value(pixel, fileChannels[c], s);
            }
        } });
} // DeepRead::renderDeep

NATRON_NAMESPACE_EXIT
