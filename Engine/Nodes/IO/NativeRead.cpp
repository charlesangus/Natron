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

#include "NativeRead.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <OpenImageIO/imageio.h>

#include <QDateTime>
#include <QFileInfo>
#include <QString>

#include <ofxImageEffect.h>
#include <ofxNatron.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/FileSystemModel.h"
#include "Engine/Format.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/IO/IoColorSpace.h"
#include "Engine/Nodes/IO/OiioReadSupport.h"
#include "Engine/Nodes/IO/RawDecodeSupport.h"
#include "Engine/Nodes/IO/RawExtensions.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/Raw/RawDevelop.h"
#include "Engine/PoolParallelFor.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

namespace {
// Bands are rounded to this many rows so the blocks of a compressed file are not split.
const int kMinBandRows = 32;

// Upper bound on the decoded bytes one band holds at a time.
const std::size_t kStagingBytes = std::size_t(16) << 20;

using OiioReadSupport::ColourChannels;
using OiioReadSupport::colourPartOf;
using OiioReadSupport::pixelAspectOf;

int
colourSubimageOf(const OiioReadSupport::Header& header,
                 const std::string& view)
{
    OiioReadSupport::PartChannels colour;

    return colourPartOf(header, view, &colour) ? colour.subimage : 0;
}

const char kCryptomattePrefix[] = "exr/cryptomatte/";

const char* const kKnobProxyThreshold = "proxyThreshold";
const char* const kKnobOriginalProxyScale = "originalProxyScale";
const char* const kKnobCustomProxyScale = "customProxyScale";
} // anonymous namespace

NativeRead::NativeRead(NodePtr node)
    : NativeEffectBase(node)
    , _filename()
    , _reload()
    , _proxy()
    , _proxyThreshold()
    , _originalProxyScale()
    , _customProxyScale()
    , _timeDomain()
    , _inputSpace()
    , _availableViews()
    , _listingMutex()
    , _listings()
    , _listingInvalidations(0)
{
}

void
NativeRead::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));
    KnobFilePtr filename = createKnob<KnobFile>(tr("Filename"));

    filename->setName(kOfxImageEffectFileParamName);
    filename->setAsInputImage();
    filename->setHintToolTip(tr("The image or image sequence to read."));
    // NativeEffectBase has no counterpart of an OpenFX clip-preferences slave param, so without
    // this the preferred metadata is only consulted once, at creation, before a file is chosen.
    filename->setIsMetadataSlave(true);
    page->addKnob(filename);
    _filename = filename;

    // Left to trigger a render: the evaluation retires the images and action results cached under
    // the old node hash, and the metadata is derived again from the file now on disk.
    KnobButtonPtr reload = filename->createReloadButton(kNatronReadParamReload,
                                                        tr("Reads the file again: forgets the frames, headers, layers and metadata read before and the "
                                                           "images decoded from them, so a file changed on disk is what the node outputs."));
    reload->setIsMetadataSlave(true);
    page->addKnob(reload);
    _reload = reload;

    KnobFilePtr proxy = createKnob<KnobFile>(tr("Proxy"));
    proxy->setName(kOfxImageEffectProxyParamName);
    proxy->setAsInputImage();
    proxy->setReloadButton(reload);
    proxy->setHintToolTip(tr("Filename of the proxy images. They are used instead of the images read from Filename "
                             "when the render scale is at or below the proxy threshold.\n"
                             "Not available for a camera raw file, which is always read at full size: downscaling the "
                             "colour filter array mosaic of a raw file would mix the colours of its photosites."));
    page->addKnob(proxy);
    _proxy = proxy;

    KnobDoublePtr proxyThreshold = createKnob<KnobDouble>(tr("Proxy Threshold"), 2);
    proxyThreshold->setName(kKnobProxyThreshold);
    proxyThreshold->setHintToolTip(tr("When the render scale is at or below this scale, the proxy images are used instead of the "
                                      "original images. It is set from the scale of the proxy images when the proxy file is "
                                      "chosen, and can be edited by checking Custom Proxy Scale."));
    proxyThreshold->setDefaultValue(1., 0);
    proxyThreshold->setDefaultValue(1., 1);
    proxyThreshold->setMinimum(0.01, 0);
    proxyThreshold->setMinimum(0.01, 1);
    proxyThreshold->setMaximum(1., 0);
    proxyThreshold->setMaximum(1., 1);
    proxyThreshold->setDisplayMinimum(0.01, 0);
    proxyThreshold->setDisplayMinimum(0.01, 1);
    proxyThreshold->setDisplayMaximum(1., 0);
    proxyThreshold->setDisplayMaximum(1., 1);
    proxyThreshold->setAnimationEnabled(false);
    proxyThreshold->setAddNewLine(false);
    page->addKnob(proxyThreshold);
    _proxyThreshold = proxyThreshold;

    KnobBoolPtr customProxyScale = createKnob<KnobBool>(tr("Custom Proxy Scale"));
    customProxyScale->setName(kKnobCustomProxyScale);
    customProxyScale->setHintToolTip(tr("Check to edit the proxy threshold and the scale of the proxy images instead of "
                                        "following the proxy files."));
    customProxyScale->setDefaultValue(false);
    customProxyScale->setAnimationEnabled(false);
    customProxyScale->setEvaluateOnChange(false);
    page->addKnob(customProxyScale);
    _customProxyScale = customProxyScale;

    KnobDoublePtr originalProxyScale = createKnob<KnobDouble>(tr("Original Proxy Scale"), 2);
    originalProxyScale->setName(kKnobOriginalProxyScale);
    originalProxyScale->setHintToolTip(tr("The scale of the proxy images relative to the original images."));
    originalProxyScale->setDefaultValue(1., 0);
    originalProxyScale->setDefaultValue(1., 1);
    originalProxyScale->setMinimum(0.01, 0);
    originalProxyScale->setMinimum(0.01, 1);
    originalProxyScale->setMaximum(1., 0);
    originalProxyScale->setMaximum(1., 1);
    originalProxyScale->setDisplayMinimum(0.01, 0);
    originalProxyScale->setDisplayMinimum(0.01, 1);
    originalProxyScale->setDisplayMaximum(1., 0);
    originalProxyScale->setDisplayMaximum(1., 1);
    originalProxyScale->setAnimationEnabled(false);
    page->addKnob(originalProxyScale);
    _originalProxyScale = originalProxyScale;

    _timeDomain.create(this, page);

    KnobStringPtr availableViews = createKnob<KnobString>(tr("Available Views"));
    availableViews->setName(kReadOIIOAvailableViewsKnobName);
    availableViews->setAnimationEnabled(false);
    availableViews->setEvaluateOnChange(false);
    availableViews->setIsPersistent(false);
    availableViews->setSecret(true);
    page->addKnob(availableViews);
    _availableViews = availableViews;

    _blackOutside = createBlackOutsideKnob(this, page);

    OcioSpaceKnobs::Description inputSpace;
    inputSpace.name = kNatronReadParamColorspace;
    inputSpace.label = tr("Colorspace");
    inputSpace.hint = tr("The OpenColorIO colorspace of the file. The image is converted from it to the project's "
                         "working space. Project default takes the colorspace the config's file rules give the file, "
                         "else the colorspace tagged in the file, else the project's default for files of its kind, "
                         "and follows them as they change; its label shows the colorspace it currently stands for. "
                         "The config's default rule does not count.");
    inputSpace.defaultHint = tr("The colorspace the config's file rules give the file, else the colorspace tagged in the "
                                "file, else the project's default for files of its kind, following them as they change.");
    _inputSpace.create(this, page, inputSpace, [this]() { return automaticInputSpace(); });
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    NodePtr node = getNode();
    if (project && node) {
        // A render can keep this effect alive after its node is destroyed, and refreshing the menu then
        // reaches the node, so the node scopes the connection. A render thread may also drop the last
        // reference while the project emits on the main thread, so the slot holds the node, and through
        // it this effect, or skips once the node no longer holds this effect.
        NodeWPtr weakNode = node;
        QObject::connect(project.get(), &Project::fileColorSpacesChanged, node.get(), [this, weakNode]() {
            NodePtr aliveNode = weakNode.lock();
            EffectInstancePtr alive = aliveNode ? aliveNode->getEffectInstance() : EffectInstancePtr();
            if (alive.get() == this) {
                _inputSpace.sourceChanged();
            }
        });
    }

    _timeDomain.refreshKnobState();
    refreshProxyKnobState();
    refreshRawKnobState();
}

void
NativeRead::onKnobsLoaded()
{
    refreshOutputDataKind();
    _inputSpace.refreshMenu();
    _inputSpace.refreshProjectDefault();
    _timeDomain.refreshKnobState();
    refreshProxyKnobState();
    refreshRawKnobState();
    refreshAvailableViews(true);
}

void
NativeRead::refreshAvailableViews(bool silent)
{
    KnobStringPtr knob = _availableViews.lock();

    if (!knob) {
        return;
    }
    // A single view needs no project view of its own, so only a file of several lists them.
    std::string value;
    const std::string path = isRawFile() ? std::string() : representativePath(ViewIdx(0));
    if (!path.empty()) {
        std::string error;
        const std::shared_ptr<const OiioReadSupport::Header> header = OiioReadSupport::readHeader(path, &error);
        if (header) {
            const std::vector<std::string> names = OiioReadSupport::viewNames(*header);
            if (names.size() > 1) {
                for (std::size_t i = 0; i < names.size(); ++i) {
                    value += (i > 0 ? "," : "") + names[i];
                }
            }
        }
    }
    if (silent) {
        // A project being loaded already holds its views, so it is not asked to create them.
        knob->blockValueChanges();
        knob->setValue(value);
        knob->unblockValueChanges();
        getNode()->refreshCreatedViews(true);
    } else if (value != knob->getValue()) {
        knob->setValue(value);
    }
}

std::string
NativeRead::projectViewName(ViewIdx view) const
{
    const std::vector<std::string> names = getApp()->getProject()->getProjectViewNames();
    const int index = view.value();

    return (index >= 0 && (std::size_t)index < names.size()) ? names[(std::size_t)index] : std::string();
}

void
NativeRead::onEffectCreated(bool mayCreateFileDialog,
                            const CreateNodeArgs& args)
{
    KnobFilePtr filename = _filename.lock();

    if (mayCreateFileDialog && filename && filename->getValue().empty() && !getApp()->isBackground()) {
        std::optional<std::pair<int, int>> frameRange;
        const std::string path = getApp()->openImageFileDialog(&frameRange);
        if (path.empty()) {
            throw std::runtime_error("");
        }
        filename->setValue(path);
        if (frameRange) {
            ReadTimeDomainKnobs::limitToFrames(this, frameRange->first, frameRange->second);
        }
    }
    _inputSpace.refreshProjectDefault();
    RawDevelop::onReadCreated(getNode(), args);
}

DataKindEnum
NativeRead::resolveOutputDataKind(bool* isAmbiguous) const
{
    if (isAmbiguous) {
        *isAmbiguous = false;
    }
    KnobFilePtr filename = _filename.lock();

    return (filename && RawExtensions::isRawPath(filename->getValue())) ? eDataKindRaw : eDataKindImage;
}

void
NativeRead::refreshOutputDataKind()
{
    NodePtr node = getNode();

    if (!node) {
        return;
    }
    // Invalidating re-checks every connection reachable from this node and repaints its edges, so
    // a new file of the same kind, by far the common case, leaves the graph alone.
    if (node->getEffectiveOutputDataKind() != resolveOutputDataKind(nullptr)) {
        node->invalidateEffectiveOutputDataKindCache();
    }
}

bool
NativeRead::isRawFile() const
{
    return resolveOutputDataKind(nullptr) == eDataKindRaw;
}

void
NativeRead::refreshRawKnobState()
{
    const bool raw = isRawFile();

    _inputSpace.setHidden(raw);
    if (KnobFilePtr proxy = _proxy.lock()) {
        proxy->setAllDimensionsEnabled(!raw);
    }
    refreshProxyKnobState();
}

bool
NativeRead::rejectUnsupportedFormat(const std::string& path)
{
    if (RawExtensions::isRawPath(path) || OiioReadSupport::isReadablePath(path)) {
        return false;
    }
    setPersistentMessage(eMessageTypeError, tr("Unsupported format: %1").arg(QString::fromStdString(path)).toStdString());

    return true;
}

namespace {
// A few files per knob: one for each distinct value a Set node gives a variable the path spells.
const std::size_t kMaxFrameListings = 16;

std::mutex g_frameListingScannedHookMutex;
std::function<void()> g_frameListingScannedHook;
} // anonymous namespace

void
NativeRead::setFrameListingScannedHookForTests(const std::function<void()>& hook)
{
    std::lock_guard<std::mutex> lock(g_frameListingScannedHookMutex);
    g_frameListingScannedHook = hook;
}

std::shared_ptr<const NativeRead::FrameListing>
NativeRead::frameListing(bool proxy) const
{
    return frameListing(proxy, getCurrentTime());
}

std::shared_ptr<const NativeRead::FrameListing>
NativeRead::frameListing(bool proxy,
                         double time) const
{
    KnobFilePtr filename = proxy ? _proxy.lock() : _filename.lock();
    std::string pattern;

    if (filename) {
        pattern = filename->getResolvedPathAt(time, ViewIdx(0));
    }
    const std::pair<bool, std::string> key(proxy, pattern);
    std::uint64_t invalidations = 0;
    {
        std::lock_guard<std::mutex> lock(_listingMutex);
        std::map<std::pair<bool, std::string>, std::shared_ptr<const FrameListing>>::const_iterator found = _listings.find(key);
        if (found != _listings.end()) {
            return found->second;
        }
        invalidations = _listingInvalidations;
    }

    std::shared_ptr<FrameListing> listing = std::make_shared<FrameListing>();
    listing->pattern = pattern;
    if (!pattern.empty()) {
        // A name with a view variable differs between the first two views even in a project of
        // one view, where the second's expands to nothing or stays as written.
        listing->namePerView = filename->getFileName(time, ViewIdx(0)) != filename->getFileName(time, ViewIdx(1));
        std::map<int, std::map<int, std::string>> sequence;
        FileSystemModel::filesListFromPattern(pattern, &sequence);
        // SequenceParsing files the matches of a pattern without a frame number under frame -1, and
        // a frame number it parses has no sign.
        if (!sequence.empty() && sequence.begin()->first >= 0) {
            listing->singleImage = false;
            for (std::map<int, std::map<int, std::string>>::const_iterator it = sequence.begin(); it != sequence.end(); ++it) {
                listing->frames.insert(it->first);
            }
        } else if (sequence.size() == 1 && !sequence.begin()->second.empty()) {
            listing->singlePath = sequence.begin()->second.begin()->second;
        }
        for (std::map<int, std::map<int, std::string>>::const_iterator frame = sequence.begin(); frame != sequence.end(); ++frame) {
            for (std::map<int, std::string>::const_iterator view = frame->second.begin(); view != frame->second.end(); ++view) {
                listing->paths.push_back(view->second);
            }
        }
    }

    std::function<void()> hook;
    {
        std::lock_guard<std::mutex> lock(g_frameListingScannedHookMutex);
        hook = g_frameListingScannedHook;
    }
    if (hook) {
        hook();
    }

    std::lock_guard<std::mutex> lock(_listingMutex);
    // An invalidation during the scan may have listed the files again since, so a scan begun
    // before it never replaces the listing kept.
    if (invalidations != _listingInvalidations) {
        std::map<std::pair<bool, std::string>, std::shared_ptr<const FrameListing>>::const_iterator found = _listings.find(key);
        if (found != _listings.end()) {
            return found->second;
        }

        return listing;
    }
    if (_listings.size() >= kMaxFrameListings) {
        _listings.erase(_listings.begin());
    }
    _listings[key] = listing;

    return listing;
}

void
NativeRead::invalidateFrameListing()
{
    std::lock_guard<std::mutex> lock(_listingMutex);
    _listings.clear();
    ++_listingInvalidations;
}

void
NativeRead::purgeCaches()
{
    // The files listed before and after the purge, since frames may have come or gone on disk.
    std::vector<std::string> paths;
    const auto addPaths = [&paths](const std::shared_ptr<const FrameListing>& listing) {
        if (listing) {
            paths.insert(paths.end(), listing->paths.begin(), listing->paths.end());
        }
    };
    {
        std::lock_guard<std::mutex> lock(_listingMutex);
        for (const auto& cached : _listings) {
            addPaths(cached.second);
        }
    }
    for (const KnobFilePtr& file : { _filename.lock(), _proxy.lock() }) {
        if (file) {
            file->invalidateFileStamp();
        }
    }
    invalidateFrameListing();
    addPaths(frameListing(false));
    addPaths(frameListing(true));
    OiioReadSupport::evictHeaders(paths);
    RawDecodeSupport::evict(paths);
    invalidateOutputMetadata();
    clearActionsCache();

    NodePtr node = getNode();
    KnobFilePtr filename = _filename.lock();
    if (!node || !filename) {
        return;
    }
    // The range read from disk lands in the time domain through knobChanged, as for a new file.
    // knobChanged still runs inside the bracket; only the renders are held back, for the caller.
    beginChanges();
    node->computeFrameRangeForReader(filename.get());
    refreshAvailableViews(false);
    refreshProxyScale();
    endChanges(true);
}

void
NativeRead::purgeCachesKeepingFileStamps()
{
    // The listing stays too: frames that came or went on disk are Reload's to pick up.
    std::vector<std::string> paths;
    {
        std::lock_guard<std::mutex> lock(_listingMutex);
        for (const auto& cached : _listings) {
            if (cached.second) {
                paths.insert(paths.end(), cached.second->paths.begin(), cached.second->paths.end());
            }
        }
    }
    OiioReadSupport::evictHeaders(paths);
    RawDecodeSupport::evict(paths);
    clearActionsCache();
}

std::string
NativeRead::pathOf(const FrameListing& listing,
                   const KnobFilePtr& filename,
                   int frame,
                   ViewIdx view)
{
    // A name with a view variable is generated for the view: SequenceParsing files the views it
    // finds on disk by its own guess of their index, not the project's.
    if (listing.singleImage && !listing.singlePath.empty() && !listing.namePerView) {
        return listing.singlePath;
    }

    return filename->getFileName(frame, view);
}

NativeRead::Target
NativeRead::targetAtTime(double time,
                         ViewIdx view,
                         bool proxy) const
{
    Target target;
    KnobFilePtr filename = proxy ? _proxy.lock() : _filename.lock();

    if (!filename || filename->getValue().empty()) {
        return target;
    }

    const std::shared_ptr<const FrameListing> listing = frameListing(proxy, time);
    const ReadTimeDomain::Settings settings = _timeDomain.settingsAt(time);
    const ReadTimeDomain::Result result = listing->singleImage ? ReadTimeDomain::resolveStill(time, settings) : ReadTimeDomain::resolve(time, settings, listing->frames);

    target.kind = result.kind;
    target.message = result.message;
    target.frame = result.frame;
    if (result.kind == ReadTimeDomain::Result::eFile) {
        target.path = pathOf(*listing, filename, result.frame, view);
    }

    return target;
}

std::string
NativeRead::representativePath(ViewIdx view,
                               bool proxy) const
{
    KnobFilePtr filename = proxy ? _proxy.lock() : _filename.lock();

    if (!filename || filename->getValue().empty()) {
        return std::string();
    }
    const std::shared_ptr<const FrameListing> listing = frameListing(proxy);
    if (!listing->singleImage) {
        return filename->getFileName(*listing->frames.begin(), view);
    }

    return pathOf(*listing, filename, 0, view);
}

namespace {
unsigned int
levelOfScale(double scale)
{
    if (!(scale > 0.)) {
        return 0;
    }

    return Image::getLevelFromScale(std::min(scale, 1.));
}
} // anonymous namespace

void
NativeRead::refreshProxyKnobState()
{
    KnobFilePtr proxy = _proxy.lock();
    KnobDoublePtr threshold = _proxyThreshold.lock();
    KnobDoublePtr original = _originalProxyScale.lock();
    KnobBoolPtr custom = _customProxyScale.lock();

    if (!proxy || !threshold || !original || !custom) {
        return;
    }
    const bool hasProxy = !proxy->getValue().empty() && !isRawFile();
    const bool isCustom = custom->getValue();
    threshold->setSecret(!hasProxy);
    custom->setSecret(!hasProxy);
    original->setSecret(!hasProxy || !isCustom);
    threshold->setAllDimensionsEnabled(isCustom);
    original->setAllDimensionsEnabled(isCustom);
}

void
NativeRead::refreshProxyScale()
{
    KnobDoublePtr threshold = _proxyThreshold.lock();
    KnobDoublePtr original = _originalProxyScale.lock();
    KnobBoolPtr custom = _customProxyScale.lock();

    if (!threshold || !original || !custom || custom->getValue() || isRawFile()) {
        return;
    }

    double x = 1.;
    double y = 1.;
    const std::string proxyPath = representativePath(ViewIdx(0), true);
    const std::string fullPath = representativePath(ViewIdx(0), false);
    if (!proxyPath.empty() && !fullPath.empty()) {
        std::string error;
        const std::shared_ptr<const OiioReadSupport::Header> fullHeader = OiioReadSupport::readHeader(fullPath, &error);
        const std::shared_ptr<const OiioReadSupport::Header> proxyHeader = OiioReadSupport::readHeader(proxyPath, &error);
        if (fullHeader && proxyHeader && !fullHeader->subimages.empty() && !proxyHeader->subimages.empty()) {
            const std::string view = projectViewName(ViewIdx(0));
            const OIIO::ImageSpec& fullSpec = fullHeader->subimages[(std::size_t)colourSubimageOf(*fullHeader, view)];
            const OIIO::ImageSpec& proxySpec = proxyHeader->subimages[(std::size_t)colourSubimageOf(*proxyHeader, view)];
            const RectI fullWindow = OiioReadSupport::dataWindowOf(fullSpec);
            const RectI proxyWindow = OiioReadSupport::dataWindowOf(proxySpec);
            if (fullWindow.width() > 0 && fullWindow.height() > 0 && proxyWindow.width() > 0 && proxyWindow.height() > 0) {
                x = (proxyWindow.width() * pixelAspectOf(proxySpec)) / (fullWindow.width() * pixelAspectOf(fullSpec));
                y = proxyWindow.height() / (double)fullWindow.height();
            }
        }
    }
    x = std::min(x, 1.);
    y = std::min(y, 1.);
    original->setValue(x, ViewSpec::all(), 0);
    original->setValue(y, ViewSpec::all(), 1);
    threshold->setValue(x, ViewSpec::all(), 0);
    threshold->setValue(y, ViewSpec::all(), 1);
}

bool
NativeRead::proxyKnobChanged(KnobI* k,
                             ValueChangedReasonEnum reason)
{
    KnobFilePtr proxy = _proxy.lock();
    KnobBoolPtr custom = _customProxyScale.lock();

    if (proxy && k == proxy.get()) {
        if (reason != eValueChangedReasonTimeChanged) {
            invalidateFrameListing();
            refreshProxyScale();
            refreshProxyKnobState();
        }

        return true;
    }
    if (custom && k == custom.get()) {
        refreshProxyScale();
        refreshProxyKnobState();

        return true;
    }

    return false;
}

bool
NativeRead::proxySourceAt(double time,
                          ViewIdx view,
                          unsigned int level,
                          Target* source,
                          unsigned int* fileLevel) const
{
    KnobDoublePtr threshold = _proxyThreshold.lock();
    KnobDoublePtr original = _originalProxyScale.lock();
    KnobFilePtr proxy = _proxy.lock();

    if (!threshold || !original || !proxy || proxy->getValue().empty() || isRawFile()) {
        return false;
    }
    const unsigned int thresholdLevel = levelOfScale(std::min(threshold->getValue(0), threshold->getValue(1)));
    const unsigned int proxyLevel = levelOfScale(std::min(original->getValue(0), original->getValue(1)));
    if (level < thresholdLevel || level < proxyLevel) {
        return false;
    }
    const Target proxyTarget = targetAtTime(time, view, true);
    if (proxyTarget.kind != ReadTimeDomain::Result::eFile) {
        return false;
    }
    *source = proxyTarget;
    *fileLevel = proxyLevel;

    return true;
}

void
NativeRead::getFrameRange(double* first,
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

std::optional<std::string>
NativeRead::automaticInputSpace() const
{
    const std::string path = representativePath(ViewIdx(0));

    // A Read without a file converts nothing, and nor does one of a camera raw file: its data is
    // sensor values, not colours, until the raw nodes develop it.
    if (path.empty() || RawExtensions::isRawPath(path)) {
        return std::string();
    }
    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!project) {
        return std::nullopt;
    }
    std::string error;
    const std::shared_ptr<const OiioReadSupport::Header> header = OiioReadSupport::readHeader(path, &error);
    if (!header || header->subimages.empty()) {
        return std::nullopt;
    }
    const OIIO::ImageSpec& spec = header->subimages[(std::size_t)colourSubimageOf(*header, projectViewName(ViewIdx(0)))];
    const std::string guess = IoColorSpace::defaultInputSpace(*project, path, spec);
    if (guess.empty()) {
        return std::nullopt;
    }

    return guess;
}

void
NativeRead::appendNodeContentHash(ContentHasher& h) const
{
    _inputSpace.appendHash(h);
}

std::string
NativeRead::colorspace() const
{
    return _inputSpace.space();
}

bool
NativeRead::colourKnobChanged(KnobI* k,
                              ValueChangedReasonEnum reason)
{
    KnobFilePtr filename = _filename.lock();

    if (filename && k == filename.get()) {
        if (reason != eValueChangedReasonTimeChanged) {
            _inputSpace.sourceChanged();
        }

        return false;
    }

    return _inputSpace.knobChanged(k, reason);
}

bool
NativeRead::knobChanged(KnobI* k,
                        ValueChangedReasonEnum reason,
                        ViewSpec /*view*/,
                        double /*time*/,
                        bool /*originatedFromMainThread*/)
{
    KnobButtonPtr reload = _reload.lock();
    if (reload && (k == reload.get())) {
        purgeCaches();
        clearPersistentMessage(false);
        // The Reload bracket hashed this node before purgeCaches() dropped the file stamps, and the
        // downstream nodes hashed the old stamps too.
        NodePtr node = getNode();
        if (node) {
            node->markHashDirty();
        }
        for (const KnobFilePtr& file : { _filename.lock(), _proxy.lock() }) {
            if (file) {
                file->reloadOtherNodesReadingTheseFiles();
            }
        }

        return true;
    }
    if (proxyKnobChanged(k, reason)) {
        return true;
    }
    if (colourKnobChanged(k, reason)) {
        return true;
    }
    KnobFilePtr filename = _filename.lock();
    if (k == filename.get()) {
        if (reason != eValueChangedReasonTimeChanged) {
            refreshOutputDataKind();
            refreshRawKnobState();
            invalidateFrameListing();
            // The filename is part of the hash, which the readers and the caches downstream follow.
            dropCachedOutputMetadata();
            refreshAvailableViews(false);
            refreshProxyScale();
        }

        return true;
    }

    return _timeDomain.knobChanged(k, reason);
}

StatusEnum
NativeRead::getPreferredMetadataAt(double time,
                                   ViewIdx view,
                                   NodeMetadata& metadata)
{
    metadata.setBitDepth(-1, eImageBitDepthFloat);
    metadata.setComponentsType(-1, eImageComponentsTypeColor);
    metadata.setNComps(-1, 4);

    metadata.setIsFrameVarying(true);
    metadata.setEdgeMode(readBlackOutside(_blackOutside, time, view));

    // The frame's own file, or the held one when the missing-frame mode holds. A frame that renders
    // black or an error has no file, so it reports the sequence's representative frame.
    const Target target = targetAtTime(time, view);
    const std::string path = target.kind == ReadTimeDomain::Result::eFile ? target.path : representativePath(view);
    if (path.empty()) {
        return eStatusOK;
    }
    std::string error;
    if (RawExtensions::isRawPath(path)) {
        const std::shared_ptr<const RawDecodeSupport::Header> raw = RawDecodeSupport::readHeader(path, &error);
        if (raw) {
            metadata.setOutputFormat(raw->format);
            metadata.setPixelAspectRatio(-1, raw->pixelAspect);
            metadata.setNComps(-1, raw->channels);
        }

        return eStatusOK;
    }
    const std::shared_ptr<const OiioReadSupport::Header> header = OiioReadSupport::readHeader(path, &error);
    if (!header || header->subimages.empty()) {
        return eStatusOK;
    }
    OiioReadSupport::PartChannels colour;
    const bool hasColour = colourPartOf(*header, projectViewName(view), &colour);
    const OIIO::ImageSpec& spec = header->subimages[hasColour ? (std::size_t)colour.subimage : 0];

    // OpenFX formats must start at (0, 0), so a positive display-window origin only widens the
    // format. Mirroring the display window within itself top to bottom always lands it at
    // [0, full_height), which is why full_y drops out.
    metadata.setOutputFormat(RectI(0, 0, spec.full_x + spec.full_width, spec.full_height));
    metadata.setPixelAspectRatio(-1, pixelAspectOf(spec));
    metadata.setNComps(-1, ColourChannels::of(colour.names, colour.index).nComps());

    return eStatusOK;
}

ImageMetadata
NativeRead::deriveOutputMetadata(double time,
                                 ViewIdx view)
{
    ImageMetadata metadata;

    NodeMetadataConstPtr own = getMetadata(time, view);
    metadata.setDouble(kNatronMetadataKeyPixelAspect, own ? own->getPixelAspectRatio(-1) : 1.);

    // A frame that loads black or an error has no file to describe, and a key whose value is
    // unknown is left out rather than published empty.
    const Target target = targetAtTime(time, view);
    if (target.kind != ReadTimeDomain::Result::eFile) {
        return metadata;
    }
    const QFileInfo info(QString::fromStdString(target.path));
    if (!info.isFile()) {
        return metadata;
    }
    metadata.setString(kNatronMetadataKeyFilePath, target.path);
    metadata.setInt(kNatronMetadataKeySourceFrame, target.frame);
    metadata.setDouble(kNatronMetadataKeyMTime, info.lastModified().toMSecsSinceEpoch() / 1000.);
    metadata.setDouble(kNatronMetadataKeyFileSize, (double)info.size());

    std::string error;
    if (RawExtensions::isRawPath(target.path)) {
        const std::shared_ptr<const RawDecodeSupport::Header> raw = RawDecodeSupport::readHeader(target.path, &error);
        if (raw) {
            metadata.setDouble(kNatronMetadataKeyPixelAspect, raw->pixelAspect);
            metadata.merge(raw->metadata, ImageMetadata::eMergePreferThis);
        }

        return metadata;
    }
    const std::shared_ptr<const OiioReadSupport::Header> header = OiioReadSupport::readHeader(target.path, &error);
    if (header && !header->subimages.empty()) {
        const std::string viewName = projectViewName(view);
        const int colourSubimage = colourSubimageOf(*header, viewName);
        const OIIO::ImageSpec& spec = header->subimages[(std::size_t)colourSubimage];
        metadata.setDouble(kNatronMetadataKeyPixelAspect, pixelAspectOf(spec));
        metadata.merge(OiioReadSupport::attributeMetadata(target.path, spec), ImageMetadata::eMergePreferThis);

        // Renderers differ in which part of a multi-part EXR carries the Cryptomatte header, and
        // many keep it on the ID parts alone. The view's own parts come first, so a stereo file's
        // other view only fills in a set this view's parts lack.
        if (header->subimages.size() > 1) {
            std::vector<OiioReadSupport::PartChannels> parts;
            OiioReadSupport::viewParts(*header, viewName, &parts);
            std::vector<int> order;
            for (const OiioReadSupport::PartChannels& part : parts) {
                order.push_back(part.subimage);
            }
            for (int i = 0; i < (int)header->subimages.size(); ++i) {
                if (std::find(order.begin(), order.end(), i) == order.end()) {
                    order.push_back(i);
                }
            }
            for (const int i : order) {
                if (i != colourSubimage) {
                    metadata.merge(OiioReadSupport::attributeMetadata(target.path, header->subimages[(std::size_t)i], kCryptomattePrefix), ImageMetadata::eMergePreferThis);
                }
            }
        }
    }

    return metadata;
}

StatusEnum
NativeRead::getRegionOfDefinition(U64 /*hash*/,
                                  double time,
                                  const RenderScale& /*scale*/,
                                  ViewIdx view,
                                  RectD* rod)
{
    const Target target = targetAtTime(time, view);

    if (target.kind == ReadTimeDomain::Result::eError) {
        setPersistentMessage(eMessageTypeError, target.message);

        return eStatusFailed;
    }
    const std::string path = target.kind == ReadTimeDomain::Result::eFile ? target.path : representativePath(view);

    if (path.empty()) {
        // The base implementation leaves the RoD null for a node without inputs, and a null RoD
        // makes renderRoI return no planes at all.
        Format format;
        getApp()->getProject()->getProjectDefaultFormat(&format);
        *rod = format.toCanonicalFormat();
        clearPersistentMessage(false);

        return eStatusOK;
    }
    if (rejectUnsupportedFormat(path)) {
        return eStatusFailed;
    }

    std::string error;
    if (RawExtensions::isRawPath(path)) {
        const std::shared_ptr<const RawDecodeSupport::Header> raw = RawDecodeSupport::readHeader(path, &error);
        if (!raw) {
            setPersistentMessage(eMessageTypeError, error.empty() ? tr("Could not read %1").arg(QString::fromStdString(path)).toStdString() : error);

            return eStatusFailed;
        }
        *rod = raw->window.toCanonical_noClipping(0, raw->pixelAspect);
        clearPersistentMessage(false);

        return eStatusOK;
    }
    const std::shared_ptr<const OiioReadSupport::Header> header = OiioReadSupport::readHeader(path, &error);
    if (!header || header->subimages.empty()) {
        setPersistentMessage(eMessageTypeError, error.empty() ? tr("Could not read %1").arg(QString::fromStdString(path)).toStdString() : error);

        return eStatusFailed;
    }
    const OIIO::ImageSpec& spec = header->subimages[(std::size_t)colourSubimageOf(*header, projectViewName(view))];
    *rod = OiioReadSupport::dataWindowOf(spec).toCanonical_noClipping(0, pixelAspectOf(spec));
    clearPersistentMessage(false);

    return eStatusOK;
}

void
NativeRead::addAcceptedComponents(int inputNb,
                                  std::list<ImageLayerDesc>* comps)
{
    NativeEffectBase::addAcceptedComponents(inputNb, comps);
    // A file layer can have two channels. Without a two-channel entry the render renders such a
    // plane into an RGB buffer and converts it back by position, so its second channel would
    // come out as the buffer's G instead of the layer's own second channel.
    comps->push_back(ImageLayerDesc::getXYComponents());
}

void
NativeRead::getComponentsNeededAndProduced(double time,
                                           ViewIdx view,
                                           EffectInstance::ComponentsNeededMap* comps,
                                           double* passThroughTime,
                                           int* passThroughView,
                                           int* passThroughInputNb)
{
    EffectInstance::getComponentsNeededAndProduced(time, view, comps, passThroughTime, passThroughView, passThroughInputNb);

    // A frame that loads nothing still lists the sequence's layers, so that the layers a graph
    // can select do not come and go with the frame.
    const Target target = targetAtTime(time, view);
    const std::string path = target.kind == ReadTimeDomain::Result::eFile ? target.path : representativePath(view);
    // A camera raw file has no layers besides its sensor data.
    if (path.empty() || RawExtensions::isRawPath(path)) {
        return;
    }
    std::string error;
    const std::shared_ptr<const OiioReadSupport::Header> header = OiioReadSupport::readHeader(path, &error);
    if (!header) {
        return;
    }
    std::vector<OiioReadSupport::FileLayer> layers;
    OiioReadSupport::fileLayers(*header, &layers, projectViewName(view));
    std::list<ImageLayerDesc>& produced = (*comps)[-1];
    for (std::vector<OiioReadSupport::FileLayer>::const_iterator it = layers.begin(); it != layers.end(); ++it) {
        produced.push_back(it->desc);
    }
}

namespace {
struct ReadPlane {
    Image* target;
    RectI rect;
    std::string path;
    int subimage;
    std::vector<int> fileChannels; // one per component, -1 for a component the file lacks
    OCIO_NAMESPACE::ConstCPUProcessorRcPtr toWorking; // null when the plane is not converted
    int rawChannels; // the channels of a camera raw file, which is decoded whole per pixel; 0 for OIIO
};

// Decodes the rows [y1, y2) of plane.rect into plane.target, through a staging buffer holding
// the file channels from the first to the last one the plane uses.
bool
decodeBand(const ReadPlane& plane,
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
            std::memset(access.pixelAt(plane.rect.x1, y), 0, (std::size_t)width * nComps * sizeof(float));
        }

        return true;
    }

    if (plane.rawChannels > 0) {
        lo = 0;
        hi = plane.rawChannels - 1;
    }
    const int span = hi - lo + 1;
    const RectI window(plane.rect.x1, y1, plane.rect.x2, y2);
    std::vector<float> staging((std::size_t)width * (y2 - y1) * span);
    if (plane.rawChannels > 0) {
        if (!RawDecodeSupport::decode(plane.path, window, staging.data(), (std::size_t)width * span, error)) {
            return false;
        }
    } else if (!OiioReadSupport::decode(plane.path, plane.subimage, lo, hi + 1, window, staging.data(), (std::size_t)width * span, error)) {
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
    }
    if (plane.toWorking) {
        for (int y = y1; y < y2; ++y) {
            if (!IoColorSpace::convertRow(*plane.toWorking, (float*)access.pixelAt(plane.rect.x1, y), width, nComps, error)) {
                return false;
            }
        }
    }

    return true;
}

void
zeroRows(Image::WriteAccess& access,
         const RectI& area,
         int nComps)
{
    for (int y = area.y1; y < area.y2; ++y) {
        std::memset(access.pixelAt(area.x1, y), 0, (std::size_t)area.width() * nComps * sizeof(float));
    }
}
} // anonymous namespace

StatusEnum
NativeRead::render(const RenderActionArgs& args)
{
    const Target target = targetAtTime(args.time, args.view);

    if (target.kind == ReadTimeDomain::Result::eError) {
        setPersistentMessage(eMessageTypeError, target.message);

        return eStatusFailed;
    }
    Target source = target;
    unsigned int fileLevel = 0;
    if (target.kind == ReadTimeDomain::Result::eFile) {
        proxySourceAt(args.time, args.view, args.mappedScale.toMipmapLevel(), &source, &fileLevel);
    }
    const std::string path = source.path;

    std::string error;
    std::shared_ptr<const OiioReadSupport::Header> header;
    std::shared_ptr<const RawDecodeSupport::Header> rawHeader;
    if (source.kind == ReadTimeDomain::Result::eFile && RawExtensions::isRawPath(path)) {
        rawHeader = RawDecodeSupport::readHeader(path, &error);
        if (!rawHeader) {
            setPersistentMessage(eMessageTypeError, error.empty() ? tr("Could not read %1").arg(QString::fromStdString(path)).toStdString() : error);

            return eStatusFailed;
        }
    } else if (source.kind == ReadTimeDomain::Result::eFile) {
        if (rejectUnsupportedFormat(path)) {
            return eStatusFailed;
        }
        header = OiioReadSupport::readHeader(path, &error);
        if (!header || header->subimages.empty()) {
            setPersistentMessage(eMessageTypeError, error.empty() ? tr("Could not read %1").arg(QString::fromStdString(path)).toStdString() : error);

            return eStatusFailed;
        }
    }
    const std::string viewName = projectViewName(args.view);
    std::vector<OiioReadSupport::FileLayer> fileLayers;
    OiioReadSupport::PartChannels colourPart;
    bool hasColour = false;
    if (header) {
        OiioReadSupport::fileLayers(*header, &fileLayers, viewName);
        hasColour = colourPartOf(*header, viewName, &colourPart);
    }

    OCIO_NAMESPACE::ConstCPUProcessorRcPtr toWorking;
    if (header) {
        std::string conversionError;
        if (!IoColorSpace::toWorkingProcessor(*getApp()->getProject(), _inputSpace.space(), _inputSpace.workingSpace(), _inputSpace.contextVariables(args.time), &toWorking, &conversionError)) {
            setPersistentMessage(eMessageTypeError, conversionError);

            return eStatusFailed;
        }
    }

    const int nThreads = appPTR->getNCPUsAvailableForEffect();
    RenderCancellation cancel(this);
    std::atomic<bool> failed(false);
    std::mutex errorMutex;

    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        const ImagePtr& image = it->second;
        if (!image) {
            continue;
        }
        if (image->getBitDepth() != eImageBitDepthFloat) {
            return eStatusFailed;
        }

        const int nComps = (int)image->getComponentsCount();
        const RectI roi = args.roi;
        const unsigned int level = args.mappedScale.toMipmapLevel();
        const unsigned int reduce = level - fileLevel;

        RectI dataWindow;
        int subimage = 0;
        bool colourPicture = it->first.isColorLayer();
        std::vector<int> fileChannels((std::size_t)nComps, -1);
        if (rawHeader) {
            if (it->first.isColorLayer()) {
                dataWindow = rawHeader->window;
                for (int c = 0; c < nComps && c < rawHeader->channels; ++c) {
                    fileChannels[(std::size_t)c] = c;
                }
            }
        } else if (header && it->first.isColorLayer()) {
            if (hasColour) {
                subimage = colourPart.subimage;
                dataWindow = OiioReadSupport::dataWindowOf(header->subimages[(std::size_t)subimage]);
                const ColourChannels colour = ColourChannels::of(colourPart.names, colourPart.index);
                for (int c = 0; c < nComps; ++c) {
                    fileChannels[(std::size_t)c] = colour.fileChannelForComponent(nComps, c);
                }
            }
        } else if (header) {
            // Matched by channel name: the plane asked for may be the registry's union of this
            // layer over several files, with channels this file lacks.
            const std::vector<std::string>& wanted = image->getComponents().getChannels();
            for (std::vector<OiioReadSupport::FileLayer>::const_iterator layer = fileLayers.begin(); layer != fileLayers.end(); ++layer) {
                if (layer->desc.getLayerID() != it->first.getLayerID()) {
                    continue;
                }
                subimage = layer->subimage;
                colourPicture = layer->colour;
                dataWindow = OiioReadSupport::dataWindowOf(header->subimages[(std::size_t)subimage]);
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
        const RectI fullRect = roi.upscalePowerOfTwo(reduce).intersect(dataWindow);
        Image* target = image.get();
        if (reduce > 0 && !fullRect.isNull()) {
            full = std::make_shared<Image>(image->getComponents(), image->getRoD(), fullRect, fileLevel, image->getPixelAspectRatio(), eImageBitDepthFloat, image->getFieldingOrder(), false);
            target = full.get();
        }

        {
            Image::WriteAccess outAccess(image.get());
            if (level > 0 || fullRect != roi) {
                zeroRows(outAccess, roi, nComps);
            }
        }

        if (fullRect.isNull()) {
            continue;
        }

        ReadPlane plane;
        plane.target = target;
        plane.rect = fullRect;
        plane.path = path;
        plane.subimage = subimage;
        plane.fileChannels = fileChannels;
        plane.rawChannels = rawHeader ? rawHeader->channels : 0;
        if (colourPicture && (nComps == 3 || nComps == 4)) {
            plane.toWorking = toWorking;
        }

        const int width = fullRect.width();
        const int height = fullRect.height();
        const int span = std::max(1, nComps);
        const int memoryRows = std::max(1, (int)(kStagingBytes / ((std::size_t)width * span * sizeof(float))));
        int rowsPerBand = std::max(kMinBandRows, ((height + nThreads - 1) / std::max(1, nThreads) + kMinBandRows - 1) / kMinBandRows * kMinBandRows);
        rowsPerBand = std::min(rowsPerBand, memoryRows);
        const int nBands = (height + rowsPerBand - 1) / rowsPerBand;

        {
            Image::WriteAccess access(target);
            const std::function<void(int)> renderBand = [&](int band) {
                if (cancel.check() || failed.load()) {
                    return;
                }
                const int y1 = fullRect.y1 + band * rowsPerBand;
                const int y2 = std::min(y1 + rowsPerBand, fullRect.y2);
                std::string bandError;
                if (!decodeBand(plane, access, nComps, y1, y2, &bandError)) {
                    std::lock_guard<std::mutex> lock(errorMutex);
                    if (!failed.exchange(true)) {
                        error = bandError;
                    }
                }
            };
            parallelForCancellable(nBands, nThreads, cancel, renderBand);
        }

        if (failed.load()) {
            setPersistentMessage(eMessageTypeError, error);

            return eStatusFailed;
        }

        if (full && !cancel.check()) {
            full->downscaleMipmap(image->getRoD(), fullRect, fileLevel, level, false, image.get());
        }
    }

    clearPersistentMessage(false);

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
