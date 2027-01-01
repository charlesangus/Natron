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

#include "UtilityRenderPass.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <tbb/parallel_for.h>

#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/cameraUtil/conformWindow.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/camera.h>
#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/renderPassState.h>
#include <pxr/imaging/hd/tokens.h>

#include "Engine/AppManager.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/Utility/Tracer.h"
#include "Engine/Nodes/Scene/Utility/UtilityCamera.h"
#include "Engine/Nodes/Scene/Utility/UtilityLight.h"
#include "Engine/Nodes/Scene/Utility/UtilityMesh.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderBuffer.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilitySubdiv.h"
#include "Engine/Nodes/Scene/Utility/WavefrontGpu.h"
#ifdef NATRON_HAVE_GPU
#include "Engine/GpuContext.h"
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
WavefrontRect
renderWindow(const HdRenderPassState& state)
{
    WavefrontRect window;
    const CameraUtilFraming& framing = state.GetFraming();

    if (framing.IsValid()) {
        window.x = framing.dataWindow.GetMinX();
        window.y = framing.dataWindow.GetMinY();
        window.width = framing.dataWindow.GetWidth();
        window.height = framing.dataWindow.GetHeight();
    } else {
        const GfVec4f& viewport = state.GetViewport();

        window.x = static_cast<int>(viewport[0]);
        window.y = static_cast<int>(viewport[1]);
        window.width = static_cast<int>(viewport[2]);
        window.height = static_cast<int>(viewport[3]);
    }

    return window;
}

// The framing's display window, which overscan leaves inside the data window, in the rows from the
// bottom that the window counts; empty without a framing.
WavefrontRect
displayWindow(const HdRenderPassState& state,
              const WavefrontRect& window)
{
    WavefrontRect display;
    const CameraUtilFraming& framing = state.GetFraming();

    if (!framing.IsValid()) {
        return display;
    }
    const GfRange2f& shown = framing.displayWindow;
    const int dataBottom = framing.dataWindow.GetMinY() + framing.dataWindow.GetHeight();

    display.x = static_cast<int>(std::lround(shown.GetMin()[0]));
    display.y = window.y + dataBottom - static_cast<int>(std::lround(shown.GetMax()[1]));
    display.width = static_cast<int>(std::lround(shown.GetMax()[0])) - display.x;
    display.height = static_cast<int>(std::lround(shown.GetMax()[1] - shown.GetMin()[1]));

    return display;
}

bool
sameWindow(const WavefrontRect& a,
           const WavefrontRect& b)
{
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

// A watched frame's samples are shown no more often than this, as showing them reads the device back.
const std::chrono::milliseconds kProgressivePublishInterval(50);

// The primvar the first primvars:<name> binding names, which is the one the meshes pull; empty with none bound.
TfToken
boundAovPrimvar(const HdRenderPassAovBindingVector& bindings)
{
    for (const HdRenderPassAovBinding& binding : bindings) {
        UtilityAov aov = UtilityAov::Color;

        if (dynamic_cast<UtilityRenderBuffer*>(binding.renderBuffer) && utilityAovFind(binding.aovName, &aov) && aov == UtilityAov::Primvar) {
            return utilityAovSuffix(binding.aovName);
        }
    }

    return TfToken();
}

} // anon namespace

UtilityAovFilm::UtilityAovFilm(const HdRenderPassAovBindingVector& bindings,
                               bool progressive,
                               std::uint32_t cryptomatteDepth)
    : _cryptomatte(cryptomatteDepth)
    , _progressive(progressive)
{
    const UtilityAovMask produced = wavefrontProducedAovs().mask;
    const TfToken primvar = boundAovPrimvar(bindings);

    for (const HdRenderPassAovBinding& binding : bindings) {
        UtilityRenderBuffer* buffer = dynamic_cast<UtilityRenderBuffer*>(binding.renderBuffer);
        UtilityAov aov = UtilityAov::Color;

        if (!buffer || !utilityAovFind(binding.aovName, &aov)) {
            continue;
        }
        _bound |= utilityAovBit(aov);
        if (aov == UtilityAov::Primvar && utilityAovSuffix(binding.aovName) != primvar) {
            continue;
        }
        if (aov == UtilityAov::LightGroup) {
            const TfToken group = utilityAovSuffix(binding.aovName);
            const std::size_t plane = std::find(_lightGroups.begin(), _lightGroups.end(), group) - _lightGroups.begin();

            if (plane == _lightGroups.size()) {
                _lightGroups.push_back(group);
                _lightGroupBuffers.emplace_back();
            }
            _lightGroupBuffers[plane].push_back(buffer);
            continue;
        }
        if (!(produced & utilityAovBit(aov))) {
            continue;
        }
        _buffers[utilityAovIndex(aov)].push_back(buffer);

        std::size_t level = 0;

        if (utilityCryptomatteLevel(aov, &level)) {
            const std::string digits = utilityAovSuffix(binding.aovName).GetString();

            _cryptomatte.bind(level, buffer, static_cast<unsigned int>((digits[0] - '0') * 10 + (digits[1] - '0')));
        }
    }
#ifdef NATRON_HAVE_GPU
    const UtilityPickLayout layout = UtilityPickLayout::of(_bound & produced);

    if (!layout.empty()) {
        _deviceAovs.reset(new UtilityDeviceAovs(layout));
        _deviceAovs->setMisses(buffersOf(UtilityAov::Depth), buffersOf(UtilityAov::PrimId), buffersOf(UtilityAov::InstanceId));
    }
#endif
}

UtilityAovFilm::~UtilityAovFilm()
{
}

UtilityDeepFilm::UtilityDeepFilm(UtilityDeepBuffer& buffer,
                                 const WavefrontAovs& flatAovs,
                                 const std::string& primvarName,
                                 const UtilityDeepSettings& settings,
                                 const std::atomic<bool>* cancel)
    : _buffer(buffer)
    , _aovs(settings.opacityOnly ? WavefrontAovs() : flatAovs)
    , _cancel(cancel)
{
    _aovs.mask &= ~(utilityAovBit(UtilityAov::CryptoObject) | utilityAovBit(UtilityAov::CryptoMaterial) | utilityAovBit(UtilityAov::CryptoAsset)
                    | utilityAovBit(UtilityAov::Volume));
    _aovs.set(UtilityAov::Color, !settings.opacityOnly);
    _aovs.set(UtilityAov::Deep, true);
    _bins = _buffer.beginFrame(_aovs, primvarName, settings);
}

UtilityDeepFilm::~UtilityDeepFilm()
{
}

void
UtilityDeepFilm::writeTile(const WavefrontTile&)
{
}

WavefrontAovs
UtilityDeepFilm::aovs() const
{
    return _aovs;
}

const WavefrontDeepBins*
UtilityDeepFilm::deepBins() const
{
    return _bins;
}

void
UtilityDeepFilm::frameDrawn()
{
    _buffer.frameDrawn(_cancel);
}

void
UtilityDeepFilm::restart()
{
    _buffer.restartFrame();
}

const std::vector<UtilityRenderBuffer*>&
UtilityAovFilm::buffersOf(UtilityAov aov) const
{
    return _buffers[utilityAovIndex(aov)];
}

bool
UtilityAovFilm::prepareTiles(const std::atomic<bool>& stop,
                             int threads)
{
    for (const std::vector<UtilityRenderBuffer*>& buffers : _buffers) {
        for (UtilityRenderBuffer* buffer : buffers) {
            if (!buffer->ensureHost(stop, threads)) {
                return false;
            }
        }
    }
    for (const std::vector<UtilityRenderBuffer*>& buffers : _lightGroupBuffers) {
        for (UtilityRenderBuffer* buffer : buffers) {
            if (!buffer->ensureHost(stop, threads)) {
                return false;
            }
        }
    }

    return true;
}

void
UtilityAovFilm::writeTile(const WavefrontTile& tile)
{
    struct Plane {
        const std::vector<UtilityRenderBuffer*>* buffers;
        const unsigned char* values;
        std::size_t components;
        std::size_t bytes;
        bool isInt;
        bool filtered;
        // A miss shows the background in the colour, the lighting lobes and the light groups; the other AOVs keep
        // their clear values.
        bool showsBackground;
        // What additive points add to each pixel's sample, as many components as the values'; null for none.
        const float* added;
        // The volumes are marched along every ray, so their plane holds a value where no surface was hit too.
        bool takesMisses;
    };
    std::vector<Plane> planes;

    planes.reserve(kUtilityAovCount + _lightGroupBuffers.size());

    for (std::size_t index = 0; index < kUtilityAovCount; ++index) {
        const UtilityAov aov = static_cast<UtilityAov>(index);
        const void* values = tile.plane(aov);
        std::size_t level = 0;

        if (!values || _buffers[index].empty() || utilityCryptomatteLevel(aov, &level)) {
            continue;
        }
        // The buffers were cleared for a frame that may stay on the device; a tile is the first need of their host pixels.
        for (UtilityRenderBuffer* buffer : _buffers[index]) {
            buffer->ensureHost();
        }
        planes.push_back(Plane {
            &_buffers[index],
            static_cast<const unsigned char*>(values),
            utilityAovComponents(aov),
            utilityAovPixelBytes(aov),
            utilityAovIsInt(aov),
            utilityAovInfo(aov).kind == UtilityAovKind::Filtered,
            aov == UtilityAov::Color || (index < 32 && ((kKernelLightingAovs >> index) & 1u)),
            aov == UtilityAov::Color ? tile.additiveColor : nullptr,
            aov == UtilityAov::Volume,
        });
    }
    if (tile.lightGroups) {
        const std::size_t pixels = static_cast<std::size_t>(tile.rect.width) * tile.rect.height;
        const std::size_t components = utilityAovComponents(UtilityAov::LightGroup);

        for (std::size_t group = 0; group < _lightGroupBuffers.size(); ++group) {
            for (UtilityRenderBuffer* buffer : _lightGroupBuffers[group]) {
                buffer->ensureHost();
            }
            planes.push_back(Plane {
                &_lightGroupBuffers[group],
                reinterpret_cast<const unsigned char*>(tile.lightGroups + group * components * pixels),
                components,
                utilityAovPixelBytes(UtilityAov::LightGroup),
                false,
                true,
                true,
                nullptr,
                false,
            });
        }
    }
    _cryptomatte.gather(tile);
    if (planes.empty()) {
        return;
    }

    std::size_t index = 0;

    for (int row = 0; row < tile.rect.height; ++row) {
        const unsigned int y = static_cast<unsigned int>(tile.rect.y + row);

        for (int column = 0; column < tile.rect.width; ++column, ++index) {
            const bool hit = tile.hitGeometry[index] != Tracer::kNoHit;
            const float weight = tile.weight ? tile.weight[index] : 1.f;
            const unsigned int x = static_cast<unsigned int>(tile.rect.x + column);

            for (const Plane& plane : planes) {
                const bool taken = hit || plane.takesMisses || (plane.showsBackground && tile.background);
                const unsigned char* pixel = taken ? plane.values + index * plane.bytes : nullptr;

                for (UtilityRenderBuffer* buffer : *plane.buffers) {
                    if (plane.isInt) {
                        buffer->addSample(x, y, reinterpret_cast<const std::int32_t*>(pixel), weight);
                    } else {
                        buffer->addSample(x, y, reinterpret_cast<const float*>(pixel), plane.components, weight, plane.filtered,
                                          plane.added ? plane.added + index * plane.components : nullptr);
                    }
                }
            }
        }
    }
} // UtilityAovFilm::writeTile

UtilityRenderBuffer*
UtilityAovFilm::deviceColor() const
{
    const std::vector<UtilityRenderBuffer*>& color = buffersOf(UtilityAov::Color);

    return (color.size() == 1) ? color.front() : nullptr;
}

UtilityDeviceAovs*
UtilityAovFilm::deviceAovs() const
{
#ifdef NATRON_HAVE_GPU
    return _deviceAovs.get();
#else
    return nullptr;
#endif
}

bool
UtilityAovFilm::showsNextPass()
{
    // Latched, so that the passDrawn() that follows shows the pass the executor finished for it.
    _showsNext = _progressive && ((_published == 0) || (std::chrono::steady_clock::now() - _publishedAt >= kProgressivePublishInterval));
    _showsNextLatched = true;

    return _showsNext;
}

void
UtilityAovFilm::passDrawn()
{
    const bool shows = _showsNextLatched ? _showsNext : showsNextPass();

    _showsNextLatched = false;
    ++_drawn;
    if (shows) {
        publish();
    }
}

void
UtilityAovFilm::frameDrawn()
{
    if (_published != _drawn) {
        publish();
    }
}

std::size_t
UtilityAovFilm::shownPasses(std::size_t done) const
{
    return _progressive ? _published : done;
}

void
UtilityAovFilm::leaveDevice()
{
#ifdef NATRON_HAVE_GPU
    if (_deviceAovs) {
        _deviceAovs->drop();
    }
#endif
    _cryptomatte.reset();
    _drawn = 0;
    _published = 0;
}

WavefrontAovs
UtilityAovFilm::aovs() const
{
    WavefrontAovs aovs(_bound);

    aovs.lightGroups = _lightGroups;

    return aovs;
}

void
UtilityAovFilm::publish()
{
    const utilityProfile::Scope timed(utilityProfile::Stage::PublishPass);

    _cryptomatte.resolve();
    for (std::size_t index = 0; index < kUtilityAovCount; ++index) {
#ifdef NATRON_HAVE_GPU
        const UtilityAov aov = static_cast<UtilityAov>(index);

        // The device AOVs publish their own buffers, kept or not.
        if (_deviceAovs && ((aov == UtilityAov::Depth) || (aov == UtilityAov::PrimId) || (aov == UtilityAov::InstanceId))) {
            continue;
        }
#endif
        for (UtilityRenderBuffer* buffer : _buffers[index]) {
            buffer->publishPass();
        }
    }
    for (const std::vector<UtilityRenderBuffer*>& buffers : _lightGroupBuffers) {
        for (UtilityRenderBuffer* buffer : buffers) {
            buffer->publishPass();
        }
    }
#ifdef NATRON_HAVE_GPU
    if (_deviceAovs) {
        std::string error;

        if (!_deviceAovs->publish(buffersOf(UtilityAov::Depth), buffersOf(UtilityAov::PrimId), buffersOf(UtilityAov::InstanceId), &error)) {
            throw std::runtime_error(error);
        }
    }
#endif
    _published = _drawn;
    _publishedAt = std::chrono::steady_clock::now();
}

namespace {
void
setBuffersConverged(const HdRenderPassAovBindingVector& bindings,
                    bool converged)
{
    for (const HdRenderPassAovBinding& binding : bindings) {
        UtilityRenderBuffer* buffer = dynamic_cast<UtilityRenderBuffer*>(binding.renderBuffer);
        UtilityDeepBuffer* deep = dynamic_cast<UtilityDeepBuffer*>(binding.renderBuffer);

        if (buffer) {
            buffer->setConverged(converged);
        } else if (deep) {
            deep->setConverged(converged);
        }
    }
}

// deferHost leaves the host pixels unfilled until the frame or a reader needs them.
void
clearBuffers(const HdRenderPassAovBindingVector& bindings,
             bool deferHost)
{
    for (const HdRenderPassAovBinding& binding : bindings) {
        UtilityRenderBuffer* buffer = dynamic_cast<UtilityRenderBuffer*>(binding.renderBuffer);

        UtilityDeepBuffer* deep = dynamic_cast<UtilityDeepBuffer*>(binding.renderBuffer);

        if (buffer) {
            buffer->clear(binding.clearValue, deferHost);
        } else if (deep) {
            deep->clear();
        }
    }
}

UtilityDeepBuffer*
boundDeepBuffer(const HdRenderPassAovBindingVector& bindings)
{
    for (const HdRenderPassAovBinding& binding : bindings) {
        UtilityDeepBuffer* deep = dynamic_cast<UtilityDeepBuffer*>(binding.renderBuffer);

        if (deep) {
            return deep;
        }
    }

    return nullptr;
}

// The binding of the deep AOV, or null when none is bound.
const HdRenderPassAovBinding*
deepBinding(const HdRenderPassAovBindingVector& bindings)
{
    for (const HdRenderPassAovBinding& binding : bindings) {
        if (dynamic_cast<UtilityDeepBuffer*>(binding.renderBuffer)) {
            return &binding;
        }
    }

    return nullptr;
}

std::uint32_t
maxCutoutsSetting(const VtValue& value)
{
    const VtValue asInt = VtValue::Cast<int>(value);

    if (asInt.IsEmpty()) {
        return kWavefrontDefaultMaxCutouts;
    }

    return static_cast<std::uint32_t>(std::max(1, asInt.UncheckedGet<int>()));
}

// A ray depth setting, never below 0.
std::uint32_t
depthSetting(const VtValue& value,
             std::uint32_t fallback)
{
    const VtValue asInt = VtValue::Cast<int>(value);

    if (asInt.IsEmpty()) {
        return fallback;
    }

    return static_cast<std::uint32_t>(std::max(0, asInt.UncheckedGet<int>()));
}

std::string
deviceSettingText(const VtValue& value)
{
    if (value.IsHolding<TfToken>()) {
        return value.UncheckedGet<TfToken>().GetString();
    }
    if (value.IsHolding<std::string>()) {
        return value.UncheckedGet<std::string>();
    }

    return value.IsEmpty() ? std::string(kUtilityDeviceAuto) : std::string();
}

int
intSetting(const VtValue& value,
           int fallback)
{
    if (value.IsHolding<int>()) {
        return value.UncheckedGet<int>();
    }
    if (value.IsHolding<long>()) {
        return static_cast<int>(value.UncheckedGet<long>());
    }
    if (value.IsHolding<double>()) {
        return static_cast<int>(value.UncheckedGet<double>());
    }
    if (value.IsHolding<float>()) {
        return static_cast<int>(value.UncheckedGet<float>());
    }

    return fallback;
}

float
floatSetting(const VtValue& value,
             float fallback)
{
    if (value.IsHolding<float>()) {
        return value.UncheckedGet<float>();
    }
    if (value.IsHolding<double>()) {
        return static_cast<float>(value.UncheckedGet<double>());
    }
    if (value.IsHolding<int>()) {
        return static_cast<float>(value.UncheckedGet<int>());
    }

    return fallback;
}

// A volume step rate setting; one at or below 0, or not a number, is the default.
float
volumeStepRateSetting(const VtValue& value)
{
    const float rate = floatSetting(value, kWavefrontDefaultVolumeStepRate);

    return (rate > 0.f && std::isfinite(rate)) ? rate : kWavefrontDefaultVolumeStepRate;
}

UtilityDeepSettings
deepSettings(const HdRenderDelegate& delegate)
{
    UtilityDeepSettings settings;

    settings.compaction.mergeDistance = std::max(0.f, floatSetting(delegate.GetRenderSetting(TfToken(kUtilitySettingDeepMergeDistance)), 0.1f));
    settings.compaction.maxSamples = std::max(0, intSetting(delegate.GetRenderSetting(TfToken(kUtilitySettingDeepMaxSamples)), 0));
    settings.compaction.alphaCull = std::max(0.f, floatSetting(delegate.GetRenderSetting(TfToken(kUtilitySettingDeepAlphaCull)), 0.f));
    settings.compaction.occlusionCutoff = floatSetting(delegate.GetRenderSetting(TfToken(kUtilitySettingDeepOcclusionCutoff)), 1.f);
    settings.workingSamples = static_cast<std::uint32_t>(std::max(1, intSetting(delegate.GetRenderSetting(TfToken(kUtilitySettingDeepWorkingSamples)), static_cast<int>(kWavefrontDefaultDeepSlots))));

    return settings;
}

// Read wide so that a side too large for a pixel's int sample count is refused rather than wrapped.
int
pixelSamplesSetting(const VtValue& value)
{
    double side = kUtilityDefaultPixelSamples;

    if (value.IsHolding<int>()) {
        side = value.UncheckedGet<int>();
    } else if (value.IsHolding<long>()) {
        side = static_cast<double>(value.UncheckedGet<long>());
    } else if (value.IsHolding<double>()) {
        side = value.UncheckedGet<double>();
    } else if (value.IsHolding<float>()) {
        side = value.UncheckedGet<float>();
    }

    const int largest = static_cast<int>(std::sqrt(static_cast<double>(std::numeric_limits<int>::max())));

    if (!std::isfinite(side) || side >= largest + 1.) {
        throw std::runtime_error("The Utility renderer's pixel samples must be at most " + std::to_string(largest) + ", not " + std::to_string(side));
    }

    return std::max(1, static_cast<int>(side));
}

WavefrontSampling
samplingSettings(const HdRenderDelegate& delegate)
{
    WavefrontSampling sampling;

    sampling.samplesPerSide = pixelSamplesSetting(delegate.GetRenderSetting(TfToken(kUtilitySettingPixelSamples)));

    const float width = floatSetting(delegate.GetRenderSetting(TfToken(kUtilitySettingFilterWidth)), kUtilityDefaultFilterWidth);

    if (!(width > 0.f) || !std::isfinite(width)) {
        throw std::runtime_error("The Utility renderer's filter width must be a positive number of pixels, not " + std::to_string(width));
    }
    sampling.filterWidth = width;
    sampling.seed = static_cast<std::uint32_t>(intSetting(delegate.GetRenderSetting(TfToken(kUtilitySettingSeed)), 0));

    const VtValue filterValue = delegate.GetRenderSetting(TfToken(kUtilitySettingPixelFilter));
    const std::string filter = filterValue.IsEmpty() ? std::string(kUtilityFilterBlackmanHarris) : deviceSettingText(filterValue);

    if (filter == kUtilityFilterBox) {
        sampling.filter = eKernelPixelFilterBox;
    } else if (filter == kUtilityFilterTriangle) {
        sampling.filter = eKernelPixelFilterTriangle;
    } else if (filter == kUtilityFilterGaussian) {
        sampling.filter = eKernelPixelFilterGaussian;
    } else if (filter == kUtilityFilterBlackmanHarris) {
        sampling.filter = eKernelPixelFilterBlackmanHarris;
    } else {
        throw std::runtime_error("The Utility renderer's pixel filter must be " kUtilityFilterBox ", " kUtilityFilterTriangle ", " kUtilityFilterGaussian " or " kUtilityFilterBlackmanHarris ", not \"" + filter + "\"");
    }

    return sampling;
}

WavefrontMapping
mappingSetting(const VtValue& value)
{
    const std::string projection = value.IsEmpty() ? std::string(kUtilityProjectionCamera) : deviceSettingText(value);

    if (projection == kUtilityProjectionCamera) {
        return WavefrontMapping::Camera;
    }
    if (projection == kUtilityProjectionSpherical) {
        return WavefrontMapping::Spherical;
    }
    if (projection == kUtilityProjectionCylindrical) {
        return WavefrontMapping::Cylindrical;
    }
    if (projection == kUtilityProjectionUvUnwrap) {
        return WavefrontMapping::UvUnwrap;
    }
    throw std::runtime_error("The Utility renderer's projection must be " kUtilityProjectionCamera ", " kUtilityProjectionSpherical ", " kUtilityProjectionCylindrical " or " kUtilityProjectionUvUnwrap ", not \"" + projection + "\"");
}

bool
rasterSetting(const VtValue& value)
{
    const std::string mode = value.IsEmpty() ? std::string(kUtilityRenderModeRaster) : deviceSettingText(value);

    if (mode == kUtilityRenderModeRay) {
        return false;
    }
    if (mode == kUtilityRenderModeRaster) {
        return true;
    }
    throw std::runtime_error("The Utility renderer's render mode must be " kUtilityRenderModeRay " or " kUtilityRenderModeRaster ", not \"" + mode + "\"");
}

WavefrontPointShape
pointShapeSetting(const VtValue& value)
{
    const std::string shape = value.IsEmpty() ? std::string(kUtilityPointShapeDisc) : deviceSettingText(value);

    if (shape == kUtilityPointShapeDisc) {
        return WavefrontPointShape::Disc;
    }
    if (shape == kUtilityPointShapeSphere) {
        return WavefrontPointShape::Sphere;
    }
    if (shape == kUtilityPointShapePixel) {
        return WavefrontPointShape::Pixel;
    }
    throw std::runtime_error("The Utility renderer's point shape must be " kUtilityPointShapeDisc ", " kUtilityPointShapeSphere " or " kUtilityPointShapePixel ", not \"" + shape + "\"");
}

WavefrontPointBlend
pointBlendSetting(const VtValue& value)
{
    const std::string blend = value.IsEmpty() ? std::string(kUtilityPointBlendOpaque) : deviceSettingText(value);

    if (blend == kUtilityPointBlendOpaque) {
        return WavefrontPointBlend::Opaque;
    }
    if (blend == kUtilityPointBlendAdditive) {
        return WavefrontPointBlend::Additive;
    }
    throw std::runtime_error("The Utility renderer's point blend must be " kUtilityPointBlendOpaque " or " kUtilityPointBlendAdditive ", not \"" + blend + "\"");
}

WavefrontMotionVectors
motionVectorsSetting(const VtValue& value)
{
    const std::string mode = value.IsEmpty() ? std::string(kUtilityMotionVectorsPixelsPerFrame) : deviceSettingText(value);

    if (mode == kUtilityMotionVectorsPixelsPerFrame) {
        return WavefrontMotionVectors::PixelsPerFrame;
    }
    if (mode == kUtilityMotionVectorsDistance) {
        return WavefrontMotionVectors::Distance;
    }
    if (mode == kUtilityMotionVectorsVelocity) {
        return WavefrontMotionVectors::Velocity;
    }
    if (mode == kUtilityMotionVectorsNormalized) {
        return WavefrontMotionVectors::Normalized;
    }
    throw std::runtime_error("The Utility renderer's motion vector mode must be " kUtilityMotionVectorsPixelsPerFrame ", " kUtilityMotionVectorsDistance ", " kUtilityMotionVectorsVelocity " or " kUtilityMotionVectorsNormalized ", not \"" + mode + "\"");
}

const char*
projectionName(WavefrontMapping mapping)
{
    switch (mapping) {
    case WavefrontMapping::Spherical:
        return "Spherical";
    case WavefrontMapping::Cylindrical:
        return "Cylindrical";
    case WavefrontMapping::UvUnwrap:
        return "UV Unwrap";
    default:
        return "Camera";
    }
}

std::string
joinedWarnings(const std::string& first,
               const std::string& second)
{
    if (first.empty() || second.empty()) {
        return first + second;
    }

    return first + "\n" + second;
}

WavefrontMotion
motionSettings(const HdRenderDelegate& delegate)
{
    WavefrontMotion motion;
    const VtValue shutter = delegate.GetRenderSetting(TfToken(kRenderDelegateUtilityShutterSetting));

    if (!shutter.IsHolding<GfVec2d>() || !(shutter.UncheckedGet<GfVec2d>()[1] > shutter.UncheckedGet<GfVec2d>()[0])) {
        return motion;
    }
    motion.open = shutter.UncheckedGet<GfVec2d>()[0];
    motion.close = shutter.UncheckedGet<GfVec2d>()[1];
    motion.segments = std::max(1, intSetting(delegate.GetRenderSetting(TfToken(kUtilitySettingShutterSegments)), kUtilityDefaultShutterSegments));

    const VtValue times = delegate.GetRenderSetting(TfToken(kRenderDelegateUtilityCameraTimesSetting));
    const VtValue views = delegate.GetRenderSetting(TfToken(kRenderDelegateUtilityCameraViewsSetting));
    const VtValue projections = delegate.GetRenderSetting(TfToken(kRenderDelegateUtilityCameraProjectionsSetting));

    if (times.IsHolding<VtDoubleArray>() && views.IsHolding<VtMatrix4dArray>() && projections.IsHolding<VtMatrix4dArray>()) {
        const VtDoubleArray& t = times.UncheckedGet<VtDoubleArray>();
        const VtMatrix4dArray& v = views.UncheckedGet<VtMatrix4dArray>();
        const VtMatrix4dArray& p = projections.UncheckedGet<VtMatrix4dArray>();

        if (t.size() > 1 && v.size() == t.size() && p.size() == t.size()) {
            motion.cameraTimes.assign(t.begin(), t.end());
            motion.cameraViews.assign(v.begin(), v.end());
            motion.cameraProjections.assign(p.begin(), p.end());
        }
    }

    return motion;
}

bool
sameSampling(const WavefrontSampling& a,
             const WavefrontSampling& b)
{
    return a.samplesPerSide == b.samplesPerSide && a.filter == b.filter && a.filterWidth == b.filterWidth && a.seed == b.seed;
}

bool
buffersAreConverged(const HdRenderPassAovBindingVector& bindings)
{
    for (const HdRenderPassAovBinding& binding : bindings) {
        if (binding.renderBuffer && !binding.renderBuffer->IsConverged()) {
            return false;
        }
    }

    return true;
}
// A dome shows behind everything, so a scene of nothing but a dome still renders.
bool
hasDomeLight(const UtilityScene::Snapshot& snapshot)
{
    return std::any_of(snapshot.lights.begin(), snapshot.lights.end(), [](const auto& entry) {
        return entry.second && entry.second->type == UtilityLightDesc::eTypeDome;
    });
}

} // anon namespace

UtilityRenderPass::UtilityRenderPass(HdRenderIndex* index,
                                     const HdRprimCollection& collection,
                                     UtilityRenderParam* renderParam)
    : HdRenderPass(index, collection)
    , _renderParam(renderParam)
{
}

UtilityRenderPass::~UtilityRenderPass()
{
    _renderParam->cancelFrameAndWait();
}

bool
UtilityRenderPass::FrameKey::operator==(const FrameKey& other) const
{
    return device == other.device && maxCutouts == other.maxCutouts && volumeStepRate == other.volumeStepRate && volumeDomeAmbient == other.volumeDomeAmbient && maxRayDepth == other.maxRayDepth && reflectionDepth == other.reflectionDepth
        && refractionDepth == other.refractionDepth && domeCameraVisibility == other.domeCameraVisibility && version == other.version && worldToView == other.worldToView && projection == other.projection
        && sameWindow(window, other.window) && sameWindow(display, other.display) && mapping == other.mapping && raster == other.raster
        && rasterSamples == other.rasterSamples && unwrap == other.unwrap && motionVectors == other.motionVectors && pointShape == other.pointShape && pointBlend == other.pointBlend && cryptomatteDepth == other.cryptomatteDepth && deep == other.deep
        && sameSampling(sampling, other.sampling) && motion == other.motion && bindings == other.bindings;
}

bool
UtilityRenderPass::IsConverged() const
{
    return _converged.load();
}

void
UtilityRenderPass::_Sync()
{
    HdRenderIndex* index = GetRenderIndex();
    const HdRenderDelegate* delegate = index->GetRenderDelegate();
    // The other subdivision settings only change the dicing, which Execute() redoes without a sync.
    const bool subdivision = utilitySubdivisionSettings(*delegate).enabled;

    if (_subdivisionSeen && subdivision != _subdivisionEnabled) {
        for (const SdfPath& id : _renderParam->subdivisionMeshes()) {
            if (index->HasRprim(id)) {
                index->GetChangeTracker().MarkRprimDirty(id, HdChangeTracker::DirtyTopology);
            }
        }
    }
    _subdivisionSeen = true;
    _subdivisionEnabled = subdivision;

    // A subdivided mesh refines its UVs with its topology.
    const UtilityUnwrapTarget unwrap = utilityUnwrapTarget(*delegate);

    if (unwrap.prim != _unwrapSeen.prim || unwrap.primvar != _unwrapSeen.primvar) {
        index->GetChangeTracker().MarkAllRprimsDirty(HdChangeTracker::DirtyTopology | HdChangeTracker::DirtyPrimvar);
    }
    _unwrapSeen = unwrap;
    for (const std::pair<SdfPath, HdDirtyBits>& prim : _renderParam->takeSyncsAgain()) {
        if (index->HasRprim(prim.first)) {
            index->GetChangeTracker().MarkRprimDirty(prim.first, prim.second);
        }
    }
}

bool
UtilityRenderPass::DicingKey::operator==(const DicingKey& other) const
{
    const UtilityDicingSettings& a = settings.dicing;
    const UtilityDicingSettings& b = other.settings.dicing;

    return settings.enabled == other.settings.enabled && settings.dicingCamera == other.settings.dicingCamera
        && settings.maxTriangles == other.settings.maxTriangles && a.rate == b.rate && a.maxLevel == b.maxLevel
        && a.space == b.space && a.offscreenScale == b.offscreenScale && a.multiplier == b.multiplier
        && camera.viewProjections == other.camera.viewProjections && camera.width == other.camera.width
        && camera.height == other.camera.height && camera.orthographic == other.camera.orthographic;
}

bool
UtilityRenderPass::diceMeshes(const HdRenderPassState& state,
                              const WavefrontFrame& frame,
                              const WavefrontMotion& motion,
                              bool hasCamera,
                              const HdRenderPassAovBindingVector& bindings)
{
    UtilityScene* const scene = _renderParam->scene();
    const std::vector<std::pair<SdfPath, UtilityMesh*>> meshes = _renderParam->dicedMeshes();

    if (meshes.empty()) {
        if (_hasDicingKey) {
            scene->setDicingWarning(std::string());
            _hasDicingKey = false;
        }

        return true;
    }

    HdRenderIndex* const index = GetRenderIndex();
    DicingKey key;
    std::string cameraWarning;

    key.settings = utilitySubdivisionSettings(*index->GetRenderDelegate());

    const UtilitySubdivisionSettings& settings = key.settings;

    // A spherical, cylindrical or unwrap render has no image plane to measure pixels on.
    if (settings.dicing.space == UtilityDicingSpace::Pixel && frame.mapping == WavefrontMapping::Camera && frame.window.width > 0 && frame.window.height > 0) {
        UtilityDicingCamera& camera = key.camera;
        const HdCamera* dicing = nullptr;

        camera.width = frame.window.width;
        camera.height = frame.window.height;
        if (!settings.dicingCamera.IsEmpty()) {
            dicing = dynamic_cast<const HdCamera*>(index->GetSprim(HdPrimTypeTokens->camera, settings.dicingCamera));
            if (!dicing) {
                cameraWarning = "Dicing Camera " + settings.dicingCamera.GetString() + " is not a camera in the scene, so subdivision surfaces were diced as the render camera sees them.";
            }
        }
        if (dicing) {
            // It is framed as the pass frames the render camera, so that its pixels are the image's.
            const std::optional<CameraUtilConformWindowPolicy>& overridePolicy = state.GetOverrideWindowPolicy();
            const CameraUtilConformWindowPolicy policy = overridePolicy ? *overridePolicy : dicing->GetWindowPolicy();
            const CameraUtilFraming& framing = state.GetFraming();
            const GfVec4f& viewport = state.GetViewport();
            const double aspect = viewport[3] != 0.f ? static_cast<double>(viewport[2]) / static_cast<double>(viewport[3]) : 1.;
            const GfMatrix4d projection = framing.IsValid() ? framing.ApplyToProjectionMatrix(dicing->ComputeProjectionMatrix(), policy)
                                                            : CameraUtilConformedWindow(dicing->ComputeProjectionMatrix(), policy, aspect);

            const UtilityCamera* const sampled = dynamic_cast<const UtilityCamera*>(dicing);

            // A still camera keeps the single frame matrix so that its dicing, and the dicing key, are unchanged.
            if (sampled && !sampled->transformMotion().empty()) {
                for (const GfMatrix4d& transform : sampled->transformMotion()) {
                    camera.viewProjections.push_back(transform.GetInverse() * projection);
                }
            } else {
                camera.viewProjections.push_back(dicing->GetTransform().GetInverse() * projection);
            }
            camera.orthographic = dicing->GetProjection() == HdCamera::Orthographic;
        } else if (hasCamera) {
            if (motion.isOpen() && !motion.cameraTimes.empty()) {
                for (const double time : motion.cameraTimes) {
                    const WavefrontFrame at = wavefrontFrameAt(frame, motion, time);

                    camera.viewProjections.push_back(at.worldToView * at.projection);
                }
            } else {
                camera.viewProjections.push_back(frame.worldToView * frame.projection);
            }
            camera.orthographic = frame.projection[2][3] == 0.;
        }
    }

    // A material edit need not dirty the meshes bound to it, so each mesh looks its displacement up here.
    std::atomic<bool> displacementStopped { false };

    tbb::parallel_for(std::size_t(0), meshes.size(), [&](std::size_t i) {
        if (!meshes[i].second->syncDisplacement(_renderParam)) {
            displacementStopped = true;
        }
    });
    if (displacementStopped) {
        return false;
    }

    bool pending = false;

    for (const std::pair<SdfPath, UtilityMesh*>& mesh : meshes) {
        pending = pending || mesh.second->dicePending();
    }
    if (_hasDicingKey && key == _dicingKey && !pending) {
        return true;
    }

    const UtilityDicingCamera* camera = key.camera.viewProjections.empty() ? nullptr : &key.camera;
    std::vector<std::vector<int>> rates(meshes.size());
    const UtilitySubdivSurfaces::StopCheck stopRates = [this]() { return _renderParam->isStopped(); };

    tbb::parallel_for(std::size_t(0), meshes.size(), [&](std::size_t i) {
        rates[i] = meshes[i].second->dicingRates(camera, settings.dicing, stopRates);
    });
    if (_renderParam->isStopped()) {
        return false;
    }

    const auto coarsened = [](const std::vector<int>& from, int halvings) {
        std::vector<int> to(from);

        for (int& rate : to) {
            rate = std::max(1, rate >> halvings);
        }

        return to;
    };
    const auto estimate = [&](int halvings) {
        std::atomic<std::size_t> total { 0 };

        tbb::parallel_for(std::size_t(0), meshes.size(), [&](std::size_t i) {
            total += meshes[i].second->estimateTriangles(halvings ? coarsened(rates[i], halvings) : rates[i]);
        });

        return total.load();
    };
    const std::size_t wanted = estimate(0);
    std::size_t total = wanted;
    int halvings = 0;

    while (total > settings.maxTriangles && halvings < settings.dicing.maxLevel) {
        ++halvings;
        total = estimate(halvings);
    }
    if (halvings > 0) {
        for (std::vector<int>& meshRates : rates) {
            meshRates = coarsened(meshRates, halvings);
        }
    }

    std::string warning = cameraWarning;

    if (halvings > 0) {
        warning += (warning.empty() ? "" : "\n") + std::string("Subdivision surfaces would be diced into about ") + std::to_string(wanted)
            + " triangles, more than Max Subdiv Triangles allows (" + std::to_string(settings.maxTriangles) + "), so they were diced "
            + std::to_string(1 << halvings) + " times coarser" + (total > settings.maxTriangles ? ", and still exceed it." : ".");
    }
    scene->setDicingWarning(warning);

    bool changes = false;

    for (std::size_t i = 0; i < meshes.size() && !changes; ++i) {
        changes = meshes[i].second->diceChanges(rates[i]);
    }
    // The scene is about to change, so the frame drawing it now would be cancelled anyway.
    if (changes && _renderParam->frameRunning()) {
        const std::lock_guard<std::mutex> l(_landingMutex);

        _renderParam->cancelFrame();
        _converged.store(false);
        setBuffersConverged(bindings, false);
    }

    std::atomic<bool> stopped { false };

    tbb::parallel_for(std::size_t(0), meshes.size(), [&](std::size_t i) {
        HdSceneDelegate* const delegate = index->GetSceneDelegateForRprim(meshes[i].first);

        if (delegate && !meshes[i].second->dice(delegate, _renderParam, rates[i])) {
            stopped = true;
        }
    });
    if (stopped) {
        return false;
    }
    _dicingKey = key;
    _hasDicingKey = true;

    return true;
}

void
UtilityRenderPass::_Execute(const HdRenderPassStateSharedPtr& renderPassState,
                            const TfTokenVector& renderTags)
{
    const utilityProfile::Scope executeTimed(utilityProfile::Stage::PassExecute);
    const HdRenderPassAovBindingVector& bindings = renderPassState->GetAovBindings();

    {
        const std::lock_guard<std::mutex> l(_landingMutex);

        if (!_frameFailure.empty()) {
            const std::string failure = _frameFailure;

            _frameFailure.clear();
            throw std::runtime_error(failure);
        }
        if (_renderParam->isStopped()) {
            _converged.store(false);
            setBuffersConverged(bindings, false);
            _frameFinished = false;

            return;
        }
    }

    // The meshes pull the primvar as they sync, which comes before this, so a newly bound one waits a pass.
    const TfToken aovPrimvar = boundAovPrimvar(bindings);

    if (aovPrimvar != _renderParam->aovPrimvar()) {
        _renderParam->setAovPrimvar(aovPrimvar);
        GetRenderIndex()->GetChangeTracker().MarkAllRprimsDirty(HdChangeTracker::DirtyPrimvar);

        const std::lock_guard<std::mutex> l(_landingMutex);

        if (_renderParam->frameRunning()) {
            _renderParam->cancelFrame();
        }
        _converged.store(false);
        setBuffersConverged(bindings, false);
        _frameFinished = false;

        return;
    }

    TfTokenVector cryptomatteAovs;

    for (const HdRenderPassAovBinding& binding : bindings) {
        UtilityAov aov = UtilityAov::Color;
        std::size_t level = 0;

        if (utilityAovFind(binding.aovName, &aov) && utilityCryptomatteLevel(aov, &level)) {
            cryptomatteAovs.push_back(binding.aovName);
        }
    }
    _renderParam->setCryptomatteAovs(cryptomatteAovs);

    UtilityScene* const scene = _renderParam->scene();

    const VtValue shown = GetRenderIndex()->GetRenderDelegate()->GetRenderSetting(TfToken(kRenderDelegateUtilityShownTagsSetting));

    if (shown.IsHolding<VtTokenArray>()) {
        const VtTokenArray& tags = shown.UncheckedGet<VtTokenArray>();

        scene->setRenderTags(TfTokenVector(tags.begin(), tags.end()));
    } else {
        scene->setRenderTags(renderTags);
    }

    const std::string deviceText = deviceSettingText(GetRenderIndex()->GetRenderDelegate()->GetRenderSetting(TfToken(kUtilitySettingDevice)));
    Device device = Device::Auto;

    if (deviceText == kUtilityDeviceGpu) {
        device = Device::Gpu;
    } else if (deviceText == kUtilityDeviceCpu) {
        device = Device::Cpu;
    } else if (deviceText != kUtilityDeviceAuto) {
        throw std::runtime_error("The Utility renderer's device must be " kUtilityDeviceAuto ", " kUtilityDeviceGpu " or " kUtilityDeviceCpu ", not \"" + deviceText + "\"");
    }

    WavefrontFrame frame;

    frame.maxCutouts = maxCutoutsSetting(GetRenderIndex()->GetRenderDelegate()->GetRenderSetting(TfToken(kUtilitySettingMaxCutouts)));
    frame.volumeStepRate = volumeStepRateSetting(GetRenderIndex()->GetRenderDelegate()->GetRenderSetting(TfToken(kUtilitySettingVolumeStepRate)));
    frame.volumeDomeAmbient = GetRenderIndex()->GetRenderDelegate()->GetRenderSetting<bool>(TfToken(kUtilitySettingVolumeDomeAmbient), true);
    frame.maxRayDepth = depthSetting(GetRenderIndex()->GetRenderDelegate()->GetRenderSetting(TfToken(kUtilitySettingMaxRayDepth)), kWavefrontDefaultMaxRayDepth);
    frame.reflectionDepth = depthSetting(GetRenderIndex()->GetRenderDelegate()->GetRenderSetting(TfToken(kUtilitySettingReflectionDepth)), kWavefrontDefaultReflectionDepth);
    frame.refractionDepth = depthSetting(GetRenderIndex()->GetRenderDelegate()->GetRenderSetting(TfToken(kUtilitySettingRefractionDepth)), kWavefrontDefaultRefractionDepth);
    frame.domeCameraVisibility = GetRenderIndex()->GetRenderDelegate()->GetRenderSetting<bool>(HdRenderSettingsTokens->domeLightCameraVisibility, true);
    frame.window = renderWindow(*renderPassState);
    frame.display = displayWindow(*renderPassState, frame.window);
    frame.mapping = mappingSetting(GetRenderIndex()->GetRenderDelegate()->GetRenderSetting(TfToken(kUtilitySettingProjection)));
    frame.sampling = samplingSettings(*GetRenderIndex()->GetRenderDelegate());
    frame.raster = rasterSetting(GetRenderIndex()->GetRenderDelegate()->GetRenderSetting(TfToken(kUtilitySettingRenderMode)));
    frame.rasterSamples = std::max(1, intSetting(GetRenderIndex()->GetRenderDelegate()->GetRenderSetting(TfToken(kUtilitySettingRasterSamples)), kWavefrontDefaultRasterSamples));
    frame.motionVectors = motionVectorsSetting(GetRenderIndex()->GetRenderDelegate()->GetRenderSetting(TfToken(kUtilitySettingMotionVectorMode)));
    frame.pointShape = pointShapeSetting(GetRenderIndex()->GetRenderDelegate()->GetRenderSetting(TfToken(kUtilitySettingPointShape)));
    frame.pointBlend = pointBlendSetting(GetRenderIndex()->GetRenderDelegate()->GetRenderSetting(TfToken(kUtilitySettingPointBlend)));
    frame.cryptomatteDepth = static_cast<std::uint32_t>(std::max(1, intSetting(GetRenderIndex()->GetRenderDelegate()->GetRenderSetting(TfToken(kUtilitySettingCryptomatteDepth)), static_cast<int>(kWavefrontDefaultCryptomatteDepth))));

    const UtilityUnwrapTarget unwrap = utilityUnwrapTarget(*GetRenderIndex()->GetRenderDelegate());

    frame.unwrapPrim = unwrap.prim;
    frame.unwrapPrimvar = unwrap.primvar;
    frame.udimTile = unwrap.udimTile;
    frame.unwrapBounces = unwrap.bounces;

    const WavefrontMotion motion = motionSettings(*GetRenderIndex()->GetRenderDelegate());

    UtilityDeepBuffer* const deepBuffer = boundDeepBuffer(bindings);
    UtilityDeepSettings deep = deepSettings(*GetRenderIndex()->GetRenderDelegate());
    if (const HdRenderPassAovBinding* binding = deepBinding(bindings)) {
        utilityDeepBindingSettings(binding->aovSettings, &deep);
    }

    const bool hasCamera = renderPassState->GetCamera() != nullptr;

    if (hasCamera) {
        frame.worldToView = renderPassState->GetWorldToViewMatrix();
        frame.projection = renderPassState->GetProjectionMatrix();
        scene->setViewToWorld(frame.worldToView.GetInverse());
    }
    if (!diceMeshes(*renderPassState, frame, motion, hasCamera, bindings)) {
        const std::lock_guard<std::mutex> l(_landingMutex);

        _converged.store(false);
        setBuffersConverged(bindings, false);
        _frameFinished = false;

        return;
    }

    FrameKey key;

    key.device = device;
    key.version = scene->version();
    key.worldToView = frame.worldToView;
    key.projection = frame.projection;
    key.window = frame.window;
    key.display = frame.display;
    key.mapping = frame.mapping;
    key.raster = frame.raster;
    key.rasterSamples = frame.rasterSamples;
    key.motionVectors = frame.motionVectors;
    key.pointShape = frame.pointShape;
    key.pointBlend = frame.pointBlend;
    key.cryptomatteDepth = frame.cryptomatteDepth;
    key.unwrap = unwrap;
    key.deep = deep;
    key.maxCutouts = frame.maxCutouts;
    key.volumeStepRate = frame.volumeStepRate;
    key.volumeDomeAmbient = frame.volumeDomeAmbient;
    key.maxRayDepth = frame.maxRayDepth;
    key.reflectionDepth = frame.reflectionDepth;
    key.refractionDepth = frame.refractionDepth;
    key.domeCameraVisibility = frame.domeCameraVisibility;
    key.sampling = frame.sampling;
    key.motion = motion;
    key.bindings = bindings;

    const bool sameFrame = _hasFrame && key == _frameKey;

    if (_renderParam->frameRunning()) {
        // Waiting for the frame here would hold up whoever holds the caller's locks, so the next
        // Execute() starts the new frame.
        if (!sameFrame) {
            const std::lock_guard<std::mutex> l(_landingMutex);

            _renderParam->cancelFrame();
            _converged.store(false);
            setBuffersConverged(bindings, false);
        }

        return;
    }

    {
        const std::lock_guard<std::mutex> l(_landingMutex);

        if (sameFrame && _frameFinished && buffersAreConverged(bindings)) {
            _converged.store(true);

            return;
        }
        _frameFinished = false;
        _converged.store(false);
        setBuffersConverged(bindings, false);
    }
    {
        const utilityProfile::Scope timed(utilityProfile::Stage::Clear);

        clearBuffers(bindings, true);
    }

    const std::size_t samplesWanted = static_cast<std::size_t>(frame.raster ? frame.rasterSamples : frame.sampling.samplesPerPixel());

    const VtValue progressiveValue = GetRenderIndex()->GetRenderDelegate()->GetRenderSetting(TfToken(kRenderDelegateUtilityProgressiveSetting));
    const bool progressive = progressiveValue.IsHolding<bool>() && progressiveValue.UncheckedGet<bool>();

    _renderParam->beginFrameProgress(samplesWanted, progressive);

    std::shared_ptr<const UtilityScene::Snapshot> snapshot;
    {
        const utilityProfile::Scope snapshotTimed(utilityProfile::Stage::SceneSnapshot);

        snapshot = std::make_shared<UtilityScene::Snapshot>(scene->snapshot());
    }

    key.version = snapshot->version;
    _frameKey = key;
    _hasFrame = true;

    // A bake of a prim the scene does not draw goes on to fail naming it.
    const bool nothingToSee = snapshot->instances.empty() && snapshot->volumeInstances.empty() && !hasDomeLight(*snapshot) && frame.mapping != WavefrontMapping::UvUnwrap;

    if (!hasCamera || frame.window.width <= 0 || frame.window.height <= 0 || nothingToSee || !wavefrontCameraIsUsable(frame)) {
        const std::lock_guard<std::mutex> l(_landingMutex);

        _frameFinished = true;
        _renderParam->setSampleProgress(samplesWanted, samplesWanted);
        setBuffersConverged(bindings, true);
        _converged.store(true);

        return;
    }

    // The thread budget belongs to this thread, not the frame's.
    const int threads = std::max(1, appPTR->getNCPUsAvailableForEffect());
    const HdRenderPassAovBindingVector frameBindings = bindings;
    const VtValue interactiveValue = GetRenderIndex()->GetRenderDelegate()->GetRenderSetting(TfToken(kRenderDelegateUtilityInteractiveSetting));
    const bool interactive = interactiveValue.IsHolding<bool>() && interactiveValue.UncheckedGet<bool>();

    (void)_renderParam->startFrame([this, snapshot, frame, motion, frameBindings, threads, device, progressive, interactive, deepBuffer, deep]() {
        const std::atomic<bool>& cancel = _renderParam->cancelFlag();
        bool finished = false;
        std::string failure;

        try {
            UtilityAovFilm film(frameBindings, progressive, frame.cryptomatteDepth);
            // The fragments are drawn in a pass of their own, after the flat AOVs', so that binding deep changes none of them.
            const bool flatDrawn = (film.aovs().any() && !deep.flatUnread) || !deepBuffer;
            std::unique_ptr<UtilityDeepFilm> deepFilm;

            if (deepBuffer) {
                const TfToken primvarSuffix = boundAovPrimvar(frameBindings);

                UtilityDeepSettings frameDeep = deep;

                frameDeep.volumes = !snapshot->volumeInstances.empty();
                deepFilm.reset(new UtilityDeepFilm(*deepBuffer, film.aovs(), primvarSuffix.IsEmpty() ? std::string() : "primvars:" + primvarSuffix.GetString(), frameDeep, &cancel));
            }
            WavefrontFrame drawn = frame;

            drawn.interactive = interactive;
            std::string rasterWarning;
            // Raster mode runs only on the GPU executor; every other way the frame renders as Ray mode does.
            const auto drawInRay = [&](const std::string& reason) {
                if (drawn.raster) {
                    drawn.raster = false;
                    rasterWarning = "Render Mode is Raster, but the frame was rendered in Ray mode: " + reason + ".";
                }
            };
            std::string renderedOn = "CPU";
            const auto drawFilm = [&](WavefrontExecutor& executor, WavefrontFilm& drawnFilm, UtilityAovFilm* flat) {
                const std::size_t wanted = static_cast<std::size_t>(drawn.raster ? drawn.rasterSamples : drawn.sampling.samplesPerPixel());
                UtilityProfileFrame profile(drawn.raster ? "Raster" : "Ray", renderedOn, drawn.window.width, drawn.window.height, static_cast<int>(wanted));

                _renderParam->setSampleProgress(0, wanted);

                const bool drew = wavefrontDrawSamples(executor, *snapshot, drawn, motion, drawnFilm, cancel, threads, [this, wanted, flat, progressive](std::size_t done) {
                    _renderParam->setSampleProgress(flat ? flat->shownPasses(done) : done, wanted);
                    // A caller waiting in waitForConverged() for the next pass shown sees it at once.
                    if (progressive) {
                        UtilityRenderBuffer::wakeConvergedWaiters();
                    }
                });

                if (drew) {
                    _renderParam->setSampleProgress(flat ? flat->shownPasses(wanted) : wanted, wanted);
                }
                profile.setFinished(drew && !cancel.load());

                return drew;
            };
            const auto drawSamples = [&](WavefrontExecutor& executor) {
                if (deepFilm) {
                    deepFilm->restart();
                }

                return (!flatDrawn || drawFilm(executor, film, &film)) && (!deepFilm || drawFilm(executor, *deepFilm, nullptr));
            };
            std::string warning;
            bool onCpu = device == Device::Cpu;

            if (deepFilm) {
                drawInRay("the deep AOV renders only in Ray mode");
            }
            if (drawn.mapping != WavefrontMapping::Camera) {
                drawInRay(std::string("the ") + projectionName(drawn.mapping) + " projection renders only in Ray mode");
            } else if (onCpu) {
                drawInRay("Device is CPU");
            }

#ifdef NATRON_HAVE_GPU
            const std::uint64_t budget = (device == Device::Auto) ? utilityGpuBudget() : 0;
            const GpuContext* gpuContext = appPTR ? appPTR->getGpuContext() : nullptr;
            const std::uint64_t generation = gpuContext ? gpuContext->generation() : 0;
            std::string remembered;

            if ((device == Device::Auto) && _renderParam->gpuFallback(snapshot->version, budget, generation, &remembered)) {
                warning = remembered;
                onCpu = true;
            }
#endif
            std::string unavailable;

            if (!onCpu) {
                WavefrontGpu* gpu = _renderParam->gpuExecutor(&unavailable);

                if (!gpu) {
                    // A frame stopped while the application's GPU was starting draws nothing, on either device.
                    const bool stopped = cancel.load();

                    if (device == Device::Gpu && !stopped) {
                        throw std::runtime_error("The Utility renderer cannot render on the GPU: " + unavailable);
                    }
                    onCpu = !stopped;
                    if (onCpu) {
                        warning = "Rendered on the CPU: " + unavailable;
                    }
                }
#ifdef NATRON_HAVE_GPU
                else {
                    if (drawn.raster) {
                        const std::string missing = gpu->missingRasterSupport();

                        if (!missing.empty()) {
                            drawInRay(missing);
                        }
                    }
                    renderedOn = "GPU (" + gpu->deviceName() + ")";
                    finished = drawSamples(*gpu);
                    if (!finished) {
                        film.leaveDevice();
                    }

                    const Tracer::Outcome outcome = finished ? Tracer::Outcome() : gpu->status();
                    const bool outOfMemory = outcome.status == Tracer::Status::OutOfMemory;
                    const bool overRange = outcome.status == Tracer::Status::OverStorageRange;
                    const bool lost = outcome.status == Tracer::Status::DeviceLost;
                    const bool unsupported = outcome.status == Tracer::Status::Unsupported;

                    const bool failed = outcome.status != Tracer::Status::Ok && outcome.status != Tracer::Status::Stopped;
                    const std::string fallback = std::string(outOfMemory       ? "The GPU ran out of memory"
                                                                 : overRange   ? "A table is larger than the GPU's storage buffer range"
                                                                 : unsupported ? "The scene is past what the GPU supports"
                                                                               : "The GPU was lost")
                        + ", so the frame was rendered on the CPU: " + outcome.message;

                    if ((outOfMemory || overRange || unsupported) && device == Device::Auto) {
                        // The scene is not tried on the GPU again until it or the budget changes, so nothing of it stays there.
                        _renderParam->rememberGpuFallback(snapshot->version, budget, generation, fallback);
                        _renderParam->dropGpuExecutor();
                    } else if (lost || (outOfMemory && gpu->sceneFailed())) {
                        _renderParam->dropGpuExecutor();
                    }
                    if (failed && device == Device::Auto && (outOfMemory || overRange || unsupported || lost)) {
                        warning = fallback;
                        renderedOn = "CPU";
                        onCpu = true;
                        // The GPU's batches that landed before the failure must not show through.
                        clearBuffers(frameBindings, false);
                    } else if (failed) {
                        throw std::runtime_error("The Utility renderer failed on the GPU: " + outcome.message);
                    }
                }
#endif
            }
            if (onCpu) {
                // The device warning already names why the frame is on the CPU.
                drawInRay("the frame was rendered on the CPU");
                utilityProfile::markPhase("cpu: draw samples");
                finished = drawSamples(*_renderParam->executor());
                utilityProfile::markPhase("cpu: samples drawn");
            }
            if (onCpu || renderedOn != "CPU") {
                const std::string why = (device == Device::Cpu) ? std::string("Device is CPU") : !unavailable.empty() ? unavailable
                                                                                                                      : warning;

                _renderParam->logFrameDevice(renderedOn, onCpu ? why : std::string());
            }

            _renderParam->setFrameReport(renderedOn, joinedWarnings(warning, rasterWarning));
        } catch (const std::exception& e) {
            failure = e.what();
            if (failure.empty()) {
                failure = "unknown exception";
            }
        } catch (...) {
            failure = "unknown exception";
        }

        const std::lock_guard<std::mutex> l(_landingMutex);

        _frameFailure = failure;
        if (finished && !cancel.load()) {
            _frameFinished = true;
            setBuffersConverged(frameBindings, true);
            _converged.store(true);
        }
    });
}

NATRON_NAMESPACE_EXIT
