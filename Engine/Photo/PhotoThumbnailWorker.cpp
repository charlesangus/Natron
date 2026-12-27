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
#include <cmath>
#include <list>
#include <memory>
#include <vector>

#include <QtCore/QByteArray>
#include <QtCore/QFile>
#include <QtCore/QList>
#include <QtCore/QTemporaryDir>
#include <QtCore/QThreadPool>
#include <QtCore/QUrl>
#include <QtNetwork/QLocalSocket>

#include <OpenImageIO/imageio.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/IO/IoColorSpace.h"
#include "Engine/Nodes/IO/OiioWriteSupport.h"
#include "Engine/Nodes/IO/RenderOutput.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/Photo/PhotoScratchApp.h"
#include "Engine/Photo/PhotoThumbnailRenderer.h"
#include "Engine/Photo/RenderOutputAttach.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/Settings.h"
#include "Engine/ViewerInstance.h"

NATRON_NAMESPACE_ENTER

const char kPhotoThumbnailWorkerSwitch[] = "photo-thumbnail-worker";

namespace {
constexpr int kJpegQuality = 90;
const char kThumbnailPurpose[] = "thumbnail";
const char kPrivatePurpose[] = "photoThumbnailRender";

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

// The scratch project is ours to edit, so the chosen output is renamed to a purpose no other
// output has and attachOutputs sees exactly one candidate.
std::string
selectOutput(const AppInstancePtr& app, std::string* purpose)
{
    const ProjectPtr project = app->getProject();
    NodesList nodes;
    project->getNodes_recursive(nodes, true);

    NodePtr chosen = pickTakeOutput(nodes, viewerFeedsOf(nodes));
    if (!chosen) {
        return "The take has no RenderOutput and no connected Viewer";
    }
    if (!isRenderOutput(chosen)) {
        const NodePtr source = chosen;
        CreateNodeArgs args(PLUGINID_NATRON_RENDEROUTPUT, project);
        chosen = app->createNode(args);
        if (!chosen || !NodeCollection::connectNodes(0, source, chosen)) {
            return "Cannot attach an output to the take's Viewer";
        }
    }

    KnobString* purposeKnob = dynamic_cast<KnobString*>(chosen->getKnobByName(kRenderOutputParamPurpose).get());
    KnobBool* useSettings = dynamic_cast<KnobBool*>(chosen->getKnobByName(kRenderOutputParamUseOutputSettings).get());
    if (!purposeKnob || !useSettings) {
        return "The take's output is not a RenderOutput";
    }
    useSettings->setValue(false);
    purposeKnob->setValue(kPrivatePurpose);
    *purpose = kPrivatePurpose;

    return std::string();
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
channelNamed(const OIIO::ImageSpec& spec,
             const char* name,
             int fallback)
{
    for (int c = 0; c < spec.nchannels && c < (int)spec.channelnames.size(); ++c) {
        if (spec.channelnames[c] == name) {
            return c;
        }
    }

    return std::min(fallback, spec.nchannels - 1);
}

// The take renders scene-linear in the working space, so the thumbnail shows it through the same
// OpenColorIO display processor as the Viewer instead of a file colourspace, which would skip the
// view's tone mapping. Only the display window is kept, as the Viewer shows.
std::string
writeDisplayThumbnail(const std::string& renderedFile,
                      const OCIO_NAMESPACE::CPUProcessor* processor,
                      const std::string& outFile)
{
    std::unique_ptr<OIIO::ImageInput> in = OIIO::ImageInput::open(renderedFile);
    if (!in) {
        return "The take did not render an image";
    }
    const OIIO::ImageSpec spec = in->spec();
    const int width = spec.full_width;
    const int height = spec.full_height;
    if ((width <= 0) || (height <= 0) || (spec.width <= 0) || (spec.height <= 0) || (spec.nchannels <= 0)) {
        return "The take rendered an empty image";
    }
    std::vector<float> data((std::size_t)spec.width * spec.height * spec.nchannels);
    if (!in->read_image(0, 0, 0, spec.nchannels, OIIO::TypeDesc::FLOAT, data.data())) {
        return "Cannot read the rendered thumbnail: " + in->geterror();
    }
    in->close();

    const int r = channelNamed(spec, "R", 0);
    const int g = channelNamed(spec, "G", 1);
    const int b = channelNamed(spec, "B", 2);
    std::vector<float> row((std::size_t)width * 3);
    std::vector<unsigned char> pixels((std::size_t)width * height * 3, 0);
    for (int y = 0; y < height; ++y) {
        std::fill(row.begin(), row.end(), 0.f);
        const int dataY = y + spec.full_y - spec.y;
        if ((dataY >= 0) && (dataY < spec.height)) {
            for (int x = 0; x < width; ++x) {
                const int dataX = x + spec.full_x - spec.x;
                if ((dataX < 0) || (dataX >= spec.width)) {
                    continue;
                }
                const float* src = &data[((std::size_t)dataY * spec.width + dataX) * spec.nchannels];
                row[x * 3] = src[r];
                row[x * 3 + 1] = src[g];
                row[x * 3 + 2] = src[b];
            }
        }
        std::string conversionError;
        if (processor && !IoColorSpace::convertRow(*processor, row.data(), width, 3, &conversionError)) {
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
handleJob(const QList<QByteArray>& fields)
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
    const std::string error = renderTakeThumbnail(decode(fields.at(2)), longEdge, decode(fields.at(3)), threads);

    if (!error.empty()) {
        return "ERR\t" + id + "\t" + encode(error) + "\n";
    }

    return "OK\t" + id + "\t" + QByteArray::number(QThreadPool::globalInstance()->maxThreadCount()) + "\n";
}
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

std::string
renderTakeThumbnail(const std::string& takeFile, int longEdge, const std::string& outFile, int threads)
{
    QTemporaryDir dir;
    if (!dir.isValid()) {
        return "Cannot create a folder for the thumbnail";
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
    std::string purpose;
    std::string error = selectOutput(scratch.app(), &purpose);
    if (!error.empty()) {
        return error;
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

    RenderOutputOverrides overrides;
    overrides.folder = dir.path().toStdString();
    overrides.stem = "thumbnail";
    overrides.fileType = std::string("exr");
    overrides.resize = std::string(kRenderOutputResizeLongEdge);
    overrides.resizeValue = longEdge;
    overrides.bitDepth = std::string(OiioWriteSupport::dataTypeId(OiioWriteSupport::DataType::Half));
    if (!working.empty()) {
        overrides.outputColourspace = working;
    }
    RenderOutputAttachResult attached = attachOutputs(project, std::vector<std::string>(1, purpose), overrides);
    if (!attached.ok()) {
        return attached.error.empty() ? std::string("The take has no output to render") : attached.error;
    }
    const NodePtr writer = attached.writers.front();
    const std::string file = attached.files.front();
    const int frame = project->currentFrame();
    scratch.restoreTopLevel();

    OutputEffectInstance* effect = dynamic_cast<OutputEffectInstance*>(writer->getEffectInstance().get());
    if (!effect) {
        return "The take's output cannot render";
    }
    // The OpenImageIO plugins reset both pools to the machine's size whenever one of their nodes is
    // made, so the cap is set once the take's graph and its writer exist.
    if (threads > 0) {
        OIIO::attribute("threads", threads);
        OIIO::attribute("exr_threads", threads);
    }
    std::list<AppInstance::RenderWork> works;
    works.push_back(AppInstance::RenderWork(effect, frame, frame, 1, false));
    scratch.app()->startWritersRendering(eRenderModeBlocking, works);

    if (!QFile::exists(QString::fromStdString(file))) {
        return "The take did not render an image";
    }

    return writeDisplayThumbnail(file, displayProcessor->cpu.get(), outFile);
}

void
applyWorkerCacheBudget()
{
    appPTR->setApplicationsCachesMaximumMemoryBytes(PhotoThumbnailRenderer::kWorkerCacheBytes);
}

int
runPhotoThumbnailWorker(const QString& serverName)
{
    applyWorkerCacheBudget();
    QLocalSocket socket;
    socket.connectToServer(serverName);
    if (!socket.waitForConnected(15000)) {
        return 1;
    }

    QByteArray buffer;
    for (;;) {
        const int newline = buffer.indexOf('\n');
        if (newline < 0) {
            const bool more = socket.waitForReadyRead(-1);
            buffer += socket.readAll();
            if (!more && buffer.indexOf('\n') < 0) {
                return 0;
            }
            continue;
        }
        const QByteArray line = buffer.left(newline);
        buffer.remove(0, newline + 1);

        socket.write(handleJob(line.split('\t')));
        socket.waitForBytesWritten(10000);
    }
}

NATRON_NAMESPACE_EXIT
