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

#include "CurveNetImageRender.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>

#include <QThread>
#include <QThreadPool>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"

NATRON_NAMESPACE_ENTER

namespace {
const std::chrono::milliseconds kCancelPoll(5);

class PoolSlotRelease {
public:
    PoolSlotRelease()
        : _released(QThreadPool::globalInstance()->contains(QThread::currentThread()))
    {
        if (_released) {
            QThreadPool::globalInstance()->releaseThread();
        }
    }

    ~PoolSlotRelease()
    {
        if (_released) {
            QThreadPool::globalInstance()->reserveThread();
        }
    }

    PoolSlotRelease(const PoolSlotRelease&) = delete;
    PoolSlotRelease& operator=(const PoolSlotRelease&) = delete;

private:
    const bool _released;
};

std::string
frameText(double frame)
{
    std::ostringstream text;
    text << frame;

    return text.str();
}

// Where each channel of the layer, and the R, G and B luminance reads, sit in a pixel of the image.
struct ChannelMap {
    std::vector<int> source;
    std::vector<bool> isAlpha;
    int luminance[3] = { -1, -1, -1 };
};

ChannelMap
mapChannels(const std::vector<std::string>& wanted,
            const Image* image)
{
    ChannelMap map;
    map.source.assign(wanted.size(), -1);
    map.isAlpha.assign(wanted.size(), false);
    if (image) {
        const std::vector<std::string>& present = image->getComponents().getChannels();
        const std::size_t nComps = std::min<std::size_t>(present.size(), image->getComponentsCount());
        for (std::size_t c = 0; c < wanted.size(); ++c) {
            map.isAlpha[c] = (wanted[c] == "A");
            for (std::size_t i = 0; i < nComps; ++i) {
                if (present[i] == wanted[c]) {
                    map.source[c] = (int)i;
                    break;
                }
            }
        }
    }

    const char* const rgb[3] = { "R", "G", "B" };
    bool hasRgb = true;
    for (int k = 0; k < 3; ++k) {
        const std::vector<std::string>::const_iterator found = std::find(wanted.begin(), wanted.end(), rgb[k]);
        map.luminance[k] = (found == wanted.end()) ? -1 : (int)(found - wanted.begin());
        hasRgb = hasRgb && (map.luminance[k] >= 0);
    }
    if (!hasRgb) {
        for (int k = 0; k < 3; ++k) {
            map.luminance[k] = (wanted.size() == 1) ? 0 : ((k < (int)wanted.size()) ? k : -1);
        }
    }

    return map;
}

class Reduction {
public:
    Reduction(std::size_t channels,
              ColorMath::LuminanceMathEnum math)
        : _math(math)
        , _sum(channels, 0.)
        , _min(channels, std::numeric_limits<double>::infinity())
        , _max(channels, -std::numeric_limits<double>::infinity())
        , _pixel(channels, 0.)
    {
    }

    double* pixel() { return _pixel.data(); }

    // Adds the pixel held by pixel(), returning false when a value of it is not finite.
    bool add(const ChannelMap& map,
             std::size_t count)
    {
        for (std::size_t c = 0; c < _pixel.size(); ++c) {
            if (!std::isfinite(_pixel[c])) {
                return false;
            }
            _sum[c] += _pixel[c] * count;
            _min[c] = std::min(_min[c], _pixel[c]);
            _max[c] = std::max(_max[c], _pixel[c]);
        }
        double rgb[3];
        for (int k = 0; k < 3; ++k) {
            rgb[k] = (map.luminance[k] >= 0) ? _pixel[map.luminance[k]] : 0.;
        }
        const double y = ColorMath::luminance(_math, rgb[0], rgb[1], rgb[2]);
        _lumSum += y * count;
        _lumMin = std::min(_lumMin, y);
        _lumMax = std::max(_lumMax, y);
        _count += count;

        return true;
    }

    void finish(CurveNetImageStatistics* statistics) const
    {
        const double n = (double)std::max<std::size_t>(_count, 1);
        statistics->mean.resize(_sum.size());
        for (std::size_t c = 0; c < _sum.size(); ++c) {
            statistics->mean[c] = _sum[c] / n;
        }
        statistics->minimum = _min;
        statistics->maximum = _max;
        statistics->luminanceMean = _lumSum / n;
        statistics->luminanceMinimum = _lumMin;
        statistics->luminanceMaximum = _lumMax;
    }

private:
    const ColorMath::LuminanceMathEnum _math;
    std::vector<double> _sum;
    std::vector<double> _min;
    std::vector<double> _max;
    std::vector<double> _pixel;
    double _lumSum = 0.;
    double _lumMin = std::numeric_limits<double>::infinity();
    double _lumMax = -std::numeric_limits<double>::infinity();
    std::size_t _count = 0;
};

template <typename PIX, int maxValue>
bool
reduceImage(const Image& image,
            const RectI& rect,
            const ChannelMap& map,
            const AbortableRenderInfo& abortInfo,
            Reduction* reduction)
{
    Image::ReadAccess access(&image);
    double* const pixel = reduction->pixel();
    for (int y = rect.y1; y < rect.y2; ++y) {
        if (abortInfo.isAborted()) {
            return true;
        }
        for (int x = rect.x1; x < rect.x2; ++x) {
            const PIX* pix = reinterpret_cast<const PIX*>(access.pixelAt(x, y));
            for (std::size_t c = 0; c < map.source.size(); ++c) {
                if (pix && (map.source[c] >= 0)) {
                    pixel[c] = pix[map.source[c]] * (1. / maxValue);
                } else {
                    pixel[c] = (pix && map.isAlpha[c]) ? 1. : 0.;
                }
            }
            if (!reduction->add(map, 1)) {
                return false;
            }
        }
    }

    return true;
}

enum class Outcome {
    Done,
    Failed,
    NotFinite,
};

Outcome
renderAndReduce(const NodePtr& source,
                double frame,
                const ImageLayerDesc& layer,
                const RectI& window,
                ColorMath::LuminanceMathEnum luminanceMath,
                const AbortableRenderInfoPtr& abortInfo,
                CurveNetImageStatistics* statistics)
{
    ImagePtr image;
    RectI rendered;
    if (!renderNodeImageOverWindow(source, frame, ViewIdx(0), layer, window, &image, &rendered, RenderContextPtr(), abortInfo)) {
        return Outcome::Failed;
    }
    if (abortInfo->isAborted()) {
        return Outcome::Failed;
    }

    const ChannelMap map = mapChannels(statistics->channels, image.get());
    Reduction reduction(statistics->channels.size(), luminanceMath);
    RectI inside;
    if (image) {
        inside = rendered.intersect(window);
    }
    const std::size_t total = (std::size_t)window.width() * (std::size_t)window.height();
    const std::size_t outside = total - (inside.isNull() ? 0 : (std::size_t)inside.width() * (std::size_t)inside.height());
    if (outside > 0) {
        std::fill(reduction.pixel(), reduction.pixel() + statistics->channels.size(), 0.);
        reduction.add(map, outside);
    }
    if (image && !inside.isNull()) {
        bool finite = true;
        switch (image->getBitDepth()) {
        case eImageBitDepthByte:
            finite = reduceImage<unsigned char, 255>(*image, inside, map, *abortInfo, &reduction);
            break;
        case eImageBitDepthShort:
            finite = reduceImage<unsigned short, 65535>(*image, inside, map, *abortInfo, &reduction);
            break;
        case eImageBitDepthFloat:
            finite = reduceImage<float, 1>(*image, inside, map, *abortInfo, &reduction);
            break;
        default:
            return Outcome::Failed;
        }
        if (!finite) {
            return Outcome::NotFinite;
        }
    }
    reduction.finish(statistics);

    return Outcome::Done;
} // renderAndReduce

struct Handoff {
    std::mutex mutex;
    std::condition_variable finished;
    bool done = false;
    Outcome outcome = Outcome::Failed;
    std::string exception;
    CurveNetImageStatistics statistics;
};
} // namespace

bool
renderImageStatistics(const NodePtr& source,
                      double frame,
                      const ImageLayerDesc& layer,
                      const RectI& window,
                      ColorMath::LuminanceMathEnum luminanceMath,
                      const CurveNetCookContext& context,
                      CurveNetImageStatistics* statistics,
                      std::string* error)
{
    const std::string name = source ? source->getFullyQualifiedName() : std::string();
    const NodePtr effective = source ? resolveDisabledNode(source, frame) : NodePtr();
    RectI format;
    RectI unusedWindow;
    if (!effective || !getNodeImageWindow(effective, frame, ViewIdx(0), &format, &unusedWindow) || format.isNull()) {
        *error = name + " has no image";

        return false;
    }
    if (window.isNull()) {
        *error = "the window sampled from " + name + " holds no pixel";

        return false;
    }
    if (context.isCancelled()) {
        return false;
    }

    Handoff handoff;
    handoff.statistics.channels = layer.getChannels();
    const AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    std::thread worker([&handoff, effective, frame, layer, window, luminanceMath, abortInfo]() {
        Outcome outcome = Outcome::Failed;
        std::string exception;
        CurveNetImageStatistics statistics;
        statistics.channels = handoff.statistics.channels;
        try {
            outcome = renderAndReduce(effective, frame, layer, window, luminanceMath, abortInfo, &statistics);
        } catch (const std::exception& e) {
            exception = e.what();
        } catch (...) {
            exception = "an unknown error occurred";
        }
        std::lock_guard<std::mutex> lock(handoff.mutex);
        handoff.outcome = outcome;
        handoff.exception = exception;
        handoff.statistics = std::move(statistics);
        handoff.done = true;
        handoff.finished.notify_all();
    });

    bool cancelled = false;
    {
        PoolSlotRelease release;
        std::unique_lock<std::mutex> lock(handoff.mutex);
        while (!handoff.done) {
            if (!cancelled && context.isCancelled()) {
                cancelled = true;
                abortInfo->setAborted();
            }
            handoff.finished.wait_for(lock, kCancelPoll);
        }
    }
    worker.join();

    if (cancelled || context.isCancelled()) {
        return false;
    }
    switch (handoff.outcome) {
    case Outcome::Done:
        *statistics = std::move(handoff.statistics);

        return true;
    case Outcome::NotFinite:
        *error = name + " has a pixel that is not a finite number at frame " + frameText(frame);

        return false;
    case Outcome::Failed:
        break;
    }
    *error = name + " could not be rendered at frame " + frameText(frame) + (handoff.exception.empty() ? std::string() : ": " + handoff.exception);

    return false;
} // renderImageStatistics

NATRON_NAMESPACE_EXIT
