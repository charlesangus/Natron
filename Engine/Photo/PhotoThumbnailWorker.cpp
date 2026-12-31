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

#include "PhotoThumbnailWorker.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <QtCore/QByteArray>
#include <QtCore/QList>
#include <QtCore/QThreadPool>
#include <QtCore/QUrl>
#include <QtNetwork/QLocalSocket>

#include <OpenImageIO/imageio.h>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/NodeGroup.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/IO/IoColorSpace.h"
#include "Engine/Nodes/IO/RenderOutput.h"
#include "Engine/Photo/PhotoScratchApp.h"
#include "Engine/Photo/PhotoThumbnailRenderer.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/Settings.h"
#include "Engine/ViewerInstance.h"

NATRON_NAMESPACE_ENTER

const char kPhotoThumbnailWorkerSwitch[] = "photo-thumbnail-worker";

namespace {
constexpr int kJpegQuality = 90;
const char kThumbnailPurpose[] = "thumbnail";
const char kCancelledError[] = "The thumbnail was cancelled";

std::string
purposeOf(const NodePtr& output)
{
    KnobString* knob = dynamic_cast<KnobString*>(output->getKnobByName(kRenderOutputParamPurpose).get());

    return knob ? knob->getValue() : std::string();
}

bool
isRenderOutput(const NodePtr& node)
{
    return node && node->getPluginID() == PLUGINID_NATRON_RENDEROUTPUT;
}

bool
isAborted(const AbortableRenderInfoPtr& abortInfo)
{
    return abortInfo && abortInfo->isAborted();
}

QByteArray
encode(const std::string& text)
{
    return QUrl::toPercentEncoding(QString::fromStdString(text));
}

std::string
decode(const QByteArray& text)
{
    return QUrl::fromPercentEncoding(text).toStdString();
}

std::string
firstListed(const std::vector<std::string>& names,
            const std::string& preferred,
            const std::string& fallback)
{
    for (const std::string* name : { &preferred, &fallback }) {
        if (!name->empty() && (std::find(names.begin(), names.end(), *name) != names.end())) {
            return *name;
        }
    }

    return names.empty() ? std::string() : names.front();
}

// The display, view and look the take's first Viewer shows; without a Viewer, the ones a Viewer
// left at Project default shows.
void
takeDisplayTransform(const ProjectPtr& project,
                     std::string* display,
                     std::string* view,
                     std::string* look)
{
    NodesList nodes;
    project->getNodes_recursive(nodes, true);
    ViewerInstance* first = nullptr;
    std::string firstPath;
    for (const NodePtr& node : nodes) {
        ViewerInstance* viewer = (node && node->isActivated()) ? node->isEffectViewer() : nullptr;
        if (!viewer) {
            continue;
        }
        const std::string path = node->getFullyQualifiedName();
        if (!first || path < firstPath) {
            first = viewer;
            firstPath = path;
        }
    }
    if (first) {
        first->getResolvedDisplayTransform(display, view, look);

        return;
    }
    display->clear();
    view->clear();
    look->clear();
    const ProjectColorManagementPtr colorManagement = project->getColorManagement();
    if (!colorManagement) {
        return;
    }
    std::string projectDisplay;
    std::string projectView;
    project->getDefaultDisplayView(&projectDisplay, &projectView);
    *display = firstListed(colorManagement->getDisplays(), projectDisplay, colorManagement->getDefaultDisplay());
    *view = firstListed(colorManagement->getViews(*display), projectView, colorManagement->getDefaultView(*display));
}

int
channelNamed(const Image& image,
             const char* name,
             int fallback)
{
    const std::vector<std::string>& present = image.getComponents().getChannels();
    const int count = (int)std::min<std::size_t>(present.size(), image.getComponentsCount());
    for (int c = 0; c < count; ++c) {
        if (present[c] == name) {
            return c;
        }
    }

    return std::min(fallback, (int)image.getComponentsCount() - 1);
}

template <typename PIX, int maxValue>
void
readRgb(const Image& image,
        const RectI& rect,
        const int index[3],
        std::vector<float>* rgb)
{
    Image::ReadAccess access(&image);
    const int width = rect.width();
    for (int y = rect.y1; y < rect.y2; ++y) {
        float* row = &(*rgb)[(std::size_t)(y - rect.y1) * width * 3];
        for (int x = rect.x1; x < rect.x2; ++x) {
            const PIX* pix = reinterpret_cast<const PIX*>(access.pixelAt(x, y));
            if (!pix) {
                continue;
            }
            for (int c = 0; c < 3; ++c) {
                row[(x - rect.x1) * 3 + c] = (float)(pix[index[c]] * (1. / maxValue));
            }
        }
    }
}

// The pixels of rect in image as linear RGB, bottom row first; those image does not cover are
// black.
bool
imageRgb(const Image& image,
         const RectI& rect,
         std::vector<float>* rgb)
{
    rgb->assign((std::size_t)rect.width() * rect.height() * 3, 0.f);
    if (image.getComponentsCount() == 0) {
        return false;
    }
    const int index[3] = { channelNamed(image, "R", 0), channelNamed(image, "G", 1), channelNamed(image, "B", 2) };
    switch (image.getBitDepth()) {
    case eImageBitDepthByte:
        readRgb<unsigned char, 255>(image, rect, index, rgb);

        return true;
    case eImageBitDepthShort:
        readRgb<unsigned short, 65535>(image, rect, index, rgb);

        return true;
    case eImageBitDepthFloat:
        readRgb<float, 1>(image, rect, index, rgb);

        return true;
    default:

        return false;
    }
}

struct Taps {
    int first = 0;
    std::vector<float> weights;
};

// The source pixels, and their weights, that each of n output pixels spread evenly over [begin,
// end) of a row of count source pixels averages: the pixels each output pixel covers, weighted by
// how much of them it covers, or a linear interpolation where an output pixel is smaller than a
// source pixel.
std::vector<Taps>
resampleTaps(double begin,
             double end,
             int n)
{
    std::vector<Taps> taps(n);
    const double step = (end - begin) / n;
    for (int i = 0; i < n; ++i) {
        Taps& tap = taps[i];
        if (step >= 1.) {
            const double lo = begin + i * step;
            const double hi = lo + step;
            tap.first = (int)std::floor(lo);
            const int last = (int)std::ceil(hi);
            for (int p = tap.first; p < last; ++p) {
                const double covered = std::min(hi, p + 1.) - std::max(lo, (double)p);
                tap.weights.push_back((float)(std::max(0., covered) / step));
            }
        } else {
            const double centre = begin + (i + 0.5) * step - 0.5;
            tap.first = (int)std::floor(centre);
            const double f = centre - tap.first;
            tap.weights = { (float)(1. - f), (float)f };
        }
    }

    return taps;
}

// src holds srcWidth x srcHeight RGB pixels, bottom row first; the result holds width x height,
// top row first, resampled from the part of src between x0..x1 and y0..y1 in src's pixel units.
std::vector<float>
resampleRgb(const std::vector<float>& src,
            int srcWidth,
            int srcHeight,
            double x0,
            double x1,
            double y0,
            double y1,
            int width,
            int height)
{
    const std::vector<Taps> columns = resampleTaps(x0, x1, width);
    const std::vector<Taps> rows = resampleTaps(y0, y1, height);

    std::vector<float> across((std::size_t)width * srcHeight * 3, 0.f);
    for (int y = 0; y < srcHeight; ++y) {
        const float* in = &src[(std::size_t)y * srcWidth * 3];
        float* out = &across[(std::size_t)y * width * 3];
        for (int x = 0; x < width; ++x) {
            const Taps& tap = columns[x];
            for (std::size_t k = 0; k < tap.weights.size(); ++k) {
                const int sx = std::min(std::max(tap.first + (int)k, 0), srcWidth - 1);
                for (int c = 0; c < 3; ++c) {
                    out[x * 3 + c] += tap.weights[k] * in[sx * 3 + c];
                }
            }
        }
    }

    std::vector<float> result((std::size_t)width * height * 3, 0.f);
    for (int y = 0; y < height; ++y) {
        const Taps& tap = rows[y];
        float* out = &result[(std::size_t)(height - 1 - y) * width * 3];
        for (std::size_t k = 0; k < tap.weights.size(); ++k) {
            const int sy = std::min(std::max(tap.first + (int)k, 0), srcHeight - 1);
            const float* in = &across[(std::size_t)sy * width * 3];
            for (int i = 0; i < width * 3; ++i) {
                out[i] += tap.weights[k] * in[i];
            }
        }
    }

    return result;
}

// The take renders scene-linear in the working space, so the thumbnail shows it through the same
// OpenColorIO display processor as the Viewer instead of a file colourspace, which would skip the
// view's tone mapping.
std::string
writeDisplayThumbnail(std::vector<float>* rgb,
                      int width,
                      int height,
                      const OCIO_NAMESPACE::CPUProcessor* processor,
                      const std::string& outFile)
{
    std::vector<unsigned char> pixels((std::size_t)width * height * 3, 0);
    for (int y = 0; y < height; ++y) {
        float* row = &(*rgb)[(std::size_t)y * width * 3];
        std::string conversionError;
        if (processor && !IoColorSpace::convertRow(*processor, row, width, 3, &conversionError)) {
            return "Cannot apply the Viewer's display transform: " + conversionError;
        }
        unsigned char* dst = &pixels[(std::size_t)y * width * 3];
        for (int i = 0; i < width * 3; ++i) {
            const float v = std::isfinite(row[i]) ? std::min(std::max(row[i], 0.f), 1.f) : 0.f;
            dst[i] = (unsigned char)std::lround(v * 255.f);
        }
    }

    std::unique_ptr<OIIO::ImageOutput> out = OIIO::ImageOutput::create(outFile);
    if (!out) {
        return "Cannot write " + outFile + ": " + OIIO::geterror();
    }
    OIIO::ImageSpec outSpec(width, height, 3, OIIO::TypeDesc::UINT8);
    outSpec.attribute("compression", "jpeg:" + std::to_string(kJpegQuality));
    bool ok = out->open(outFile, outSpec) && out->write_image(OIIO::TypeDesc::UINT8, pixels.data());
    ok = out->close() && ok;
    if (!ok) {
        return "Cannot write " + outFile + ": " + out->geterror();
    }

    return std::string();
}

QByteArray
cancelledReply(const QByteArray& id)
{
    return "CANCELLED\t" + id + "\n";
}

QByteArray
handleJob(const QList<QByteArray>& fields,
          const AbortableRenderInfoPtr& abortInfo)
{
    const QByteArray id = fields.value(1);
    if (fields.size() != 6 || fields.at(0) != "JOB") {
        return "ERR\t" + id + "\t" + encode("Malformed thumbnail job") + "\n";
    }
    const int longEdge = fields.at(4).toInt();
    const int threads = std::max(1, fields.at(5).toInt());
    if (appPTR->getCurrentSettings()->getNumberOfThreads() != threads) {
        appPTR->setNumberOfThreads(threads);
    }
    const std::string error = renderTakeThumbnail(decode(fields.at(2)), longEdge, decode(fields.at(3)), threads, abortInfo);

    if (!error.empty()) {
        return abortInfo->isAborted() ? cancelledReply(id) : ("ERR\t" + id + "\t" + encode(error) + "\n");
    }

    return "OK\t" + id + "\t" + QByteArray::number(QThreadPool::globalInstance()->maxThreadCount()) + "\n";
}

// The parent's lines, read on a thread of their own so that a CANCEL reaches the job the main
// thread is rendering. The descriptor is read and written with plain system calls: a QLocalSocket
// would read from the main thread whenever it runs the event loop or waits for a write.
class JobChannel {
public:
    JobChannel(int fd,
               const QByteArray& pending)
        : _fd(fd)
    {
        _reader = std::thread([this, pending]() { readLines(pending); });
    }

    ~JobChannel()
    {
        ::shutdown(_fd, SHUT_RDWR);
        _reader.join();
        ::close(_fd);
    }

    JobChannel(const JobChannel&) = delete;
    JobChannel& operator=(const JobChannel&) = delete;

    // Blocks until the next job; false once the parent has closed and no job is left. *cancelled
    // tells a job cancelled while it waited.
    bool next(QList<QByteArray>* fields,
              AbortableRenderInfoPtr* abortInfo,
              bool* cancelled)
    {
        std::unique_lock<std::mutex> lock(_mutex);
        _wake.wait(lock, [this]() { return !_jobs.empty() || _closed; });
        if (_jobs.empty()) {
            return false;
        }
        Job job = _jobs.front();
        _jobs.pop_front();
        *fields = job.fields;
        *cancelled = job.cancelled;
        _running = job.fields.value(1);
        _runningAbort = AbortableRenderInfo::create(true, 0);
        *abortInfo = _runningAbort;

        return true;
    }

    void finished()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _running.clear();
        _runningAbort.reset();
    }

    bool write(const QByteArray& reply)
    {
        const char* data = reply.constData();
        std::size_t left = (std::size_t)reply.size();
        while (left > 0) {
            const ssize_t written = ::send(_fd, data, left, MSG_NOSIGNAL);
            if (written < 0) {
                if (errno == EINTR) {
                    continue;
                }

                return false;
            }
            data += written;
            left -= (std::size_t)written;
        }

        return true;
    }

private:
    struct Job {
        QList<QByteArray> fields;
        bool cancelled = false;
    };

    void readLines(QByteArray buffer)
    {
        char chunk[4096];
        for (;;) {
            int newline;
            while ((newline = buffer.indexOf('\n')) >= 0) {
                const QList<QByteArray> fields = buffer.left(newline).split('\t');
                buffer.remove(0, newline + 1);
                received(fields);
            }
            const ssize_t got = ::read(_fd, chunk, sizeof(chunk));
            if (got < 0 && errno == EINTR) {
                continue;
            }
            if (got <= 0) {
                break;
            }
            buffer.append(chunk, (int)got);
        }
        std::lock_guard<std::mutex> lock(_mutex);
        _closed = true;
        if (_runningAbort) {
            _runningAbort->setAborted();
        }
        for (Job& job : _jobs) {
            job.cancelled = true;
        }
        _wake.notify_all();
    }

    void received(const QList<QByteArray>& fields)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (fields.value(0) == "CANCEL") {
            const QByteArray id = fields.value(1);
            if (_runningAbort && id == _running) {
                _runningAbort->setAborted();
            }
            for (Job& job : _jobs) {
                if (job.fields.value(1) == id) {
                    job.cancelled = true;
                }
            }

            return;
        }
        Job job;
        job.fields = fields;
        _jobs.push_back(job);
        _wake.notify_all();
    }

    const int _fd;
    std::mutex _mutex;
    std::condition_variable _wake;
    std::deque<Job> _jobs;
    QByteArray _running;
    AbortableRenderInfoPtr _runningAbort;
    bool _closed = false;
    std::thread _reader;
};
} // namespace

std::vector<TakeViewerFeed>
viewerFeedsOf(const NodesList& nodes)
{
    std::vector<TakeViewerFeed> feeds;
    for (const NodePtr& node : nodes) {
        if (node && node->isActivated() && node->isEffectViewer() && node->getInput(0)) {
            TakeViewerFeed feed;
            feed.viewerPath = node->getFullyQualifiedName();
            feed.feed = node->getInput(0);
            feeds.push_back(feed);
        }
    }

    return feeds;
}

NodePtr
pickTakeOutput(const NodesList& nodes, const std::vector<TakeViewerFeed>& viewerFeeds)
{
    NodePtr thumbnail;
    NodePtr first;
    std::string thumbnailPath;
    std::string firstPath;
    for (const NodePtr& node : nodes) {
        if (!isRenderOutput(node) || !node->isActivated()) {
            continue;
        }
        const std::string path = node->getFullyQualifiedName();
        if (!first || path < firstPath) {
            first = node;
            firstPath = path;
        }
        if (purposeOf(node) == kThumbnailPurpose && (!thumbnail || path < thumbnailPath)) {
            thumbnail = node;
            thumbnailPath = path;
        }
    }
    if (thumbnail) {
        return thumbnail;
    }
    if (first) {
        return first;
    }
    const TakeViewerFeed* firstFeed = nullptr;
    for (const TakeViewerFeed& feed : viewerFeeds) {
        if (feed.feed && (!firstFeed || feed.viewerPath < firstFeed->viewerPath)) {
            firstFeed = &feed;
        }
    }

    return firstFeed ? firstFeed->feed : NodePtr();
}

ThumbnailSize
thumbnailSize(const RectI& format,
              double par,
              int longEdge)
{
    const double displayWidth = format.width() * ((par > 0.) ? par : 1.);
    const double displayHeight = format.height();
    const double scale = longEdge / std::max(displayWidth, displayHeight);
    ThumbnailSize size;
    size.width = std::max(1, (int)std::lround(displayWidth * scale));
    size.height = std::max(1, (int)std::lround(displayHeight * scale));

    return size;
}

unsigned int
thumbnailMipmapLevel(int edge,
                     int length)
{
    unsigned int level = 0;
    if (length <= 0) {
        return level;
    }
    while ((level < 30) && (((std::int64_t)length << (level + 1)) <= (std::int64_t)edge)) {
        ++level;
    }

    return level;
}

unsigned int
thumbnailMipmapLevel(const RectI& format,
                     const ThumbnailSize& size)
{
    return std::min(thumbnailMipmapLevel(format.width(), size.width), thumbnailMipmapLevel(format.height(), size.height));
}

std::string
renderTakeThumbnail(const std::string& takeFile,
                    int longEdge,
                    const std::string& outFile,
                    int threads,
                    const AbortableRenderInfoPtr& abortInfo,
                    TakeThumbnailRenderInfo* info)
{
    if (longEdge <= 0) {
        return "The thumbnail has no size";
    }
    PhotoScratchApp scratch;
    if (!scratch.app()) {
        return "Cannot create a project for the thumbnail";
    }
    Project::OpenTarget target;
    QString refusal;
    if (!Project::classifyOpenTarget(QString::fromStdString(takeFile), &target, &refusal)) {
        return refusal.toStdString();
    }
    const ProjectPtr project = scratch.app()->getProject();
    if (!project->loadProject(QString(), target.source)) {
        return "Cannot load " + takeFile;
    }
    if (isAborted(abortInfo)) {
        return kCancelledError;
    }
    NodesList nodes;
    project->getNodes_recursive(nodes, true);
    // A RenderOutput passes its input through untouched, so the chosen one, or the Viewer's feed,
    // is rendered directly.
    const NodePtr output = pickTakeOutput(nodes, viewerFeedsOf(nodes));
    if (!output) {
        return "The take has no RenderOutput and no connected Viewer";
    }

    const std::string working = project->getWorkingColorSpace();
    std::string display;
    std::string view;
    std::string look;
    takeDisplayTransform(project, &display, &view, &look);
    const ProjectColorManagementPtr colorManagement = project->getColorManagement();
    if (!colorManagement || display.empty() || view.empty()) {
        return "The project's colour config has no display to show the take on";
    }
    std::string displayError;
    const ProjectColorManagement::DisplayProcessorPtr displayProcessor = colorManagement->getDisplayProcessor(working, display, view, look, &displayError);
    if (!displayProcessor) {
        return displayError.empty() ? std::string("Cannot build the Viewer's display transform") : displayError;
    }

    const double frame = project->currentFrame();
    scratch.restoreTopLevel();
    RectI format;
    RectI window;
    if (!getNodeImageWindow(output, frame, ViewIdx(0), &format, &window) || format.isNull()) {
        return "The take's output has no format";
    }
    const EffectInstancePtr effect = output->getEffectInstance();
    const NodeMetadataConstPtr metadata = effect ? effect->getRenderMetadata(frame, ViewIdx(0)) : NodeMetadataConstPtr();
    const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    const ThumbnailSize size = thumbnailSize(format, par, longEdge);
    const unsigned int level = thumbnailMipmapLevel(format, size);
    const RectI pixelRect = format.downscalePowerOfTwoSmallestEnclosing(level);

    // The OpenImageIO plugins reset both pools to the machine's size whenever one of their nodes is
    // made, so the cap is set once the take's graph exists.
    if (threads > 0) {
        OIIO::attribute("threads", threads);
        OIIO::attribute("exr_threads", threads);
    }
    ImagePtr image;
    RectI rendered;
    const bool ok = renderNodeImageIfAny(output, frame, ViewIdx(0), level, pixelRect, ImageLayerDesc::getRGBAComponents(), &image, &rendered, abortInfo);
    if (isAborted(abortInfo)) {
        return kCancelledError;
    }
    if (!ok) {
        return "The take did not render an image";
    }

    // A node without render-scale support hands back its image at another level, so the display
    // window is read at the level the image has.
    const unsigned int imageLevel = image ? image->getMipmapLevel() : level;
    const RectI source = format.downscalePowerOfTwoSmallestEnclosing(imageLevel);
    std::vector<float> rgb;
    if (image) {
        if (!imageRgb(*image, source, &rgb)) {
            return "The take rendered an image with no colour channels";
        }
    } else {
        rgb.assign((std::size_t)source.width() * source.height() * 3, 0.f);
    }

    const int width = size.width;
    const int height = size.height;
    const double toLevel = 1. / (double)(1 << imageLevel);
    std::vector<float> resized = resampleRgb(rgb, source.width(), source.height(),
                                             format.x1 * toLevel - source.x1, format.x2 * toLevel - source.x1,
                                             format.y1 * toLevel - source.y1, format.y2 * toLevel - source.y1,
                                             width, height);
    if (isAborted(abortInfo)) {
        return kCancelledError;
    }
    if (info) {
        info->mipmapLevel = level;
        info->renderedRect = rendered;
        info->width = width;
        info->height = height;
    }

    return writeDisplayThumbnail(&resized, width, height, displayProcessor->cpu.get(), outFile);
}

void
applyWorkerCacheBudget()
{
    appPTR->setApplicationsCachesMaximumMemoryBytes(PhotoThumbnailRenderer::kWorkerCacheBytes);
}

void
applyWorkerSettings()
{
    const SettingsPtr settings = appPTR->getCurrentSettings();
    settings->setSaveSettings(false);
    const KnobChoicePtr demosaic = settings->getKnobByNameAndType<KnobChoice>("zoomedOutDemosaic");
    if (demosaic) {
        demosaic->setValueFromID("fast", 0);
    }
}

int
runPhotoThumbnailWorkerOn(int fd,
                          const QByteArray& pending)
{
    JobChannel channel(fd, pending);
    QList<QByteArray> fields;
    AbortableRenderInfoPtr abortInfo;
    bool cancelled = false;
    while (channel.next(&fields, &abortInfo, &cancelled)) {
        const QByteArray reply = cancelled ? cancelledReply(fields.value(1)) : handleJob(fields, abortInfo);
        channel.finished();
        if (!channel.write(reply)) {
            break;
        }
    }

    return 0;
}

int
runPhotoThumbnailWorker(const QString& serverName)
{
    applyWorkerCacheBudget();
    applyWorkerSettings();
    QLocalSocket socket;
    socket.connectToServer(serverName);
    if (!socket.waitForConnected(15000)) {
        return 1;
    }
    const int fd = ::fcntl((int)socket.socketDescriptor(), F_DUPFD_CLOEXEC, 0);
    if (fd < 0) {
        return 1;
    }
    // The flag is shared with Qt's descriptor, which set it; the reader thread blocks instead.
    const int flags = ::fcntl(fd, F_GETFL);
    if ((flags < 0) || (::fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) < 0)) {
        ::close(fd);

        return 1;
    }
    const QByteArray pending = socket.readAll();
    // Closing Qt's descriptor without shutdown() leaves the connection open through the duplicate.
    socket.abort();

    return runPhotoThumbnailWorkerOn(fd, pending);
}

NATRON_NAMESPACE_EXIT
