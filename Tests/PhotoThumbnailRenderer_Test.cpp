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

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include <signal.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <QByteArray>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QImage>
#include <QLocalServer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QString>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include "BaseTest.h"
#include "Native/RawFixtures.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/MemoryInfo.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/IO/IoColorSpace.h"
#include "Engine/Nodes/IO/RenderOutput.h"
#include "Engine/Nodes/Transform/StillsCrop.h"
#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Photo/PhotoTakes.h"
#include "Engine/Photo/PhotoThumbnailRenderer.h"
#include "Engine/Photo/PhotoThumbnailWorker.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"

NATRON_NAMESPACE_USING

namespace {
struct Outcome {
    bool ready = false;
    bool failed = false;
    QByteArray jpeg;
    QString error;
};

class ThumbnailRendererFixture : public BaseTest {
protected:
    struct Library {
        std::shared_ptr<PhotoCatalog> catalog;
        std::string catalogPath;
        std::string image;
        std::int64_t imageId = 0;
    };

    // The image is a flat grey, so any rendered difference comes from the take's graph.
    void makeLibrary(const QTemporaryDir& dir, Library* library)
    {
        const std::string folder = std::filesystem::canonical(dir.path().toStdString()).string();
        library->image = folder + "/IMG_0001.png";
        QImage image(16, 8, QImage::Format_RGB32);
        image.fill(QColor(128, 128, 128));
        ASSERT_TRUE(image.save(QString::fromStdString(library->image)));

        library->catalogPath = folder + "/lib" + PhotoCatalog::extension();
        library->catalog.reset(new PhotoCatalog);
        ASSERT_EQ(std::string(), library->catalog->create(library->catalogPath));
        {
            PhotoCatalog::ImageWriter writer(*library->catalog);
            ASSERT_EQ(std::string(), writer.error());
            PhotoCatalog::ImageRecord record;
            record.folder = folder;
            record.filename = "IMG_0001.png";
            bool inserted = false;
            ASSERT_EQ(std::string(), writer.begin());
            ASSERT_EQ(std::string(), writer.insert(record, &inserted));
            ASSERT_EQ(std::string(), writer.commit());
            ASSERT_TRUE(inserted);
        }
        ASSERT_EQ(std::string(), library->catalog->imageIdForPath(library->image, &library->imageId));
        ASSERT_TRUE(library->imageId != 0);
        ASSERT_EQ(std::string(), createTake(*library->catalog, library->imageId, "", std::string(), nullptr));
    }

    static Outcome renderOnce(PhotoThumbnailRenderer& renderer, std::int64_t imageId)
    {
        Outcome outcome;
        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailReady, &loop, [&](qlonglong, qlonglong, qlonglong, const QByteArray& jpeg) {
            outcome.ready = true;
            outcome.jpeg = jpeg;
            loop.quit();
        });
        QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailFailed, &loop, [&](qlonglong, qlonglong, const QString& error) {
            outcome.failed = true;
            outcome.error = error;
            loop.quit();
        });
        renderer.request(imageId, PhotoThumbnailRenderer::kDefaultTake);
        timeout.start(120000);
        loop.exec();
        QObject::disconnect(&renderer, nullptr, &loop, nullptr);

        return outcome;
    }

    // Runs the event loop until done() holds or timeoutMs passes; returns done().
    static bool waitUntil(const std::function<bool()>& done, int timeoutMs)
    {
        if (done()) {
            return true;
        }
        QEventLoop loop;
        QTimer poll;
        QTimer giveUp;
        giveUp.setSingleShot(true);
        QObject::connect(&poll, &QTimer::timeout, &loop, [&]() {
            if (done()) {
                loop.quit();
            }
        });
        QObject::connect(&giveUp, &QTimer::timeout, &loop, &QEventLoop::quit);
        poll.start(1);
        giveUp.start(timeoutMs);
        loop.exec();

        return done();
    }

    static bool processExists(qint64 pid)
    {
        return QFileInfo::exists(QStringLiteral("/proc/%1").arg(pid));
    }

    // A zombie has ended; it is left unreaped where the process it was reparented to does not reap.
    static bool processEnded(qint64 pid)
    {
        const std::string state = procStatField(pid, 3);

        return state.empty() || state == "Z" || state == "X";
    }

    // Field n of /proc/<pid>/stat, counted from 1 as proc(5) does; empty when the process is gone.
    static std::string procStatField(qint64 pid, int n)
    {
        std::ifstream file("/proc/" + std::to_string(pid) + "/stat");
        std::string line;
        if (!std::getline(file, line)) {
            return std::string();
        }
        // The command name, field 2, is in parentheses and may hold spaces.
        const std::string::size_type close = line.rfind(')');
        if (close == std::string::npos) {
            return std::string();
        }
        std::istringstream rest(line.substr(close + 1));
        std::string token;
        for (int field = 3; rest >> token; ++field) {
            if (field == n) {
                return token;
            }
        }

        return std::string();
    }

    static double meanLuma(const QByteArray& jpeg)
    {
        QImage image;
        if (!image.loadFromData(jpeg)) {
            return -1.;
        }
        double sum = 0.;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                sum += qGray(image.pixel(x, y));
            }
        }

        return sum / (double)(image.width() * image.height());
    }

    // One line per node of the open take: plugin, script name, inputs, and a Grade's multiply, so a failed
    // comparison shows whether the saved graph holds the Grade and where it sits.
    static std::string describeTake(const AppInstancePtr& app)
    {
        NodesList nodes;
        app->getProject()->getNodes_recursive(nodes, true);
        std::string out;
        for (const NodePtr& node : nodes) {
            out += "[" + node->getPluginID() + " " + node->getScriptName_mt_safe() + " <-";
            for (int i = 0; i < node->getNInputs(); ++i) {
                const NodePtr input = node->getInput(i);
                out += " " + (input ? input->getScriptName_mt_safe() : std::string("none"));
            }
            KnobColor* multiply = dynamic_cast<KnobColor*>(node->getKnobByName(kGradeParamMultiply).get());
            if (multiply) {
                out += " multiply=";
                for (int d = 0; d < multiply->getDimension(); ++d) {
                    out += std::to_string(multiply->getValue(d)) + (d + 1 < multiply->getDimension() ? "," : "");
                }
            }
            out += "] ";
        }

        return out;
    }

    static std::string describeLibrary(const Library& library, const std::string& file)
    {
        std::string key;
        std::string error;
        PhotoThumbnailRenderer::sourceKeyOfFile(file, &key, &error);
        std::vector<PhotoCatalog::TakeRow> takes;
        library.catalog->takesOfImage(library.imageId, &takes);
        std::string out = "take file " + file + " key " + (key.empty() ? error : key) + " catalog takes:";
        for (const PhotoCatalog::TakeRow& take : takes) {
            out += " (id " + std::to_string(take.id) + " name '" + take.name + "' latestVersion " + std::to_string(take.latestVersion) + ")";
        }

        return out;
    }

    // Puts a Grade that halves the image between the take's Read and its RenderOutput and saves the take.
    void halveExposure(const Library& library)
    {
        TakeName mainTake;
        ASSERT_TRUE(catalogTakeName(library.image, "", 1, &mainTake));
        AppInstancePtr opened;
        ASSERT_EQ(std::string(), openTake(getApp(), mainTake, &opened));
        ASSERT_TRUE(opened != nullptr);
        const ProjectPtr project = opened->getProject();
        NodesList nodes;
        project->getNodes_recursive(nodes, true);
        NodePtr output;
        for (const NodePtr& node : nodes) {
            if (node->getPluginID() == PLUGINID_NATRON_RENDEROUTPUT) {
                output = node;
            }
        }
        ASSERT_TRUE(output != nullptr);
        NodePtr source = output->getInput(0);
        ASSERT_TRUE(source != nullptr);

        CreateNodeArgs args(PLUGINID_NATRON_GRADE, project);
        NodePtr grade = opened->createNode(args);
        ASSERT_TRUE(grade != nullptr);
        KnobColor* multiply = dynamic_cast<KnobColor*>(grade->getKnobByName(kGradeParamMultiply).get());
        ASSERT_TRUE(multiply != nullptr);
        // Alpha stays at 1: a halved alpha would be divided back out when the premultiplied image is written without one.
        multiply->setValues(0.5, 0.5, 0.5, 1., ViewSpec::all(), eValueChangedReasonNatronInternalEdited);
        ASSERT_TRUE(NodeCollection::connectNodes(0, grade, output, true));
        ASSERT_EQ(std::string(), saveTake(opened));
        savedGraph = describeTake(opened);
    }

    // Cuts the take's crop to a quarter off its left margin and saves the take.
    void cropLeftQuarter(const Library& library)
    {
        TakeName mainTake;
        ASSERT_TRUE(catalogTakeName(library.image, "", 1, &mainTake));
        AppInstancePtr opened;
        ASSERT_EQ(std::string(), openTake(getApp(), mainTake, &opened));
        ASSERT_TRUE(opened != nullptr);
        NodesList nodes;
        opened->getProject()->getNodes_recursive(nodes, true);
        NodePtr crop;
        for (const NodePtr& node : nodes) {
            if (node->getPluginID() == PLUGINID_NATRON_STILLSCROP) {
                crop = node;
            }
        }
        ASSERT_TRUE(crop != nullptr);
        KnobChoice* aspect = dynamic_cast<KnobChoice*>(crop->getKnobByName(kStillsCropParamAspect).get());
        ASSERT_TRUE(aspect != nullptr);
        aspect->setValueFromID("free", 0);
        KnobDouble* marginLeft = dynamic_cast<KnobDouble*>(crop->getKnobByName(kStillsCropParamMarginLeft).get());
        ASSERT_TRUE(marginLeft != nullptr);
        marginLeft->setValue(25.);
        ASSERT_EQ(std::string(), saveTake(opened));
    }

    std::string savedGraph;
};

const char kOrphanPidFileEnv[] = "NATRON_TEST_THUMBNAIL_ORPHAN_PID_FILE";

class ThumbnailRendererLifetime : public ThumbnailRendererFixture {
};

class ThumbnailRendererOrphanHelper : public ThumbnailRendererFixture {
};

qint64
readPidFile(const QString& file)
{
    std::ifstream in(file.toStdString());
    long long pid = 0;
    if (!(in >> pid)) {
        return 0;
    }

    return static_cast<qint64>(pid);
}
} // namespace

TEST_F(ThumbnailRendererFixture, TheThumbnailOfACroppedTakeHasTheCroppedShape)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }
    getApp()->setPhotoCatalog(library.catalog);

    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([]() { return false; });
    renderer.setCatalog(library.catalog.get());

    const Outcome plain = renderOnce(renderer, library.imageId);
    ASSERT_TRUE(plain.ready) << plain.error.toStdString();
    QImage plainImage;
    ASSERT_TRUE(plainImage.loadFromData(plain.jpeg));
    EXPECT_NEAR(2., (double)plainImage.width() / plainImage.height(), 0.05) << "the 16x8 source is 2:1";

    cropLeftQuarter(library);
    if (HasFatalFailure()) {
        return;
    }
    const Outcome cropped = renderOnce(renderer, library.imageId);
    ASSERT_TRUE(cropped.ready) << cropped.error.toStdString();
    QImage croppedImage;
    ASSERT_TRUE(croppedImage.loadFromData(cropped.jpeg));
    EXPECT_NEAR(1.5, (double)croppedImage.width() / croppedImage.height(), 0.05) << "a quarter off the left of 16x8 is 12x8";

    renderer.setCatalog(nullptr);
    getApp()->setPhotoCatalog(std::shared_ptr<PhotoCatalog>());
}

TEST_F(ThumbnailRendererFixture, RendersTheTakeThroughItsGraphAndCachesIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }
    getApp()->setPhotoCatalog(library.catalog);

    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([]() { return false; });
    renderer.setCatalog(library.catalog.get());

    const std::string takeFile = library.image + ".v001.ntpz";
    const Outcome plain = renderOnce(renderer, library.imageId);
    ASSERT_TRUE(plain.ready) << plain.error.toStdString();
    const std::string plainInfo = describeLibrary(library, takeFile);
    EXPECT_EQ(1, renderer.renderCount());
    const double plainLuma = meanLuma(plain.jpeg);
    EXPECT_GT(plainLuma, 0.);

    const Outcome again = renderOnce(renderer, library.imageId);
    ASSERT_TRUE(again.ready);
    EXPECT_EQ(1, renderer.renderCount()) << "an unchanged take is answered from the catalog";

    halveExposure(library);
    if (HasFatalFailure()) {
        return;
    }
    const Outcome graded = renderOnce(renderer, library.imageId);
    ASSERT_TRUE(graded.ready) << graded.error.toStdString();
    EXPECT_EQ(2, renderer.renderCount()) << "a re-saved take renders again";
    const double gradedLuma = meanLuma(graded.jpeg);
    EXPECT_GT(gradedLuma, 0.);
    EXPECT_LT(gradedLuma, plainLuma - 10.)
        << "source grey is 128; plain luma " << plainLuma << ", graded luma " << gradedLuma
        << ", render count " << renderer.renderCount()
        << "\nbefore the Grade: " << plainInfo
        << "\nafter the Grade:  " << describeLibrary(library, takeFile)
        << "\ngraph saved with the Grade: " << savedGraph
        << "\nsame jpeg as plain: " << (graded.jpeg == plain.jpeg ? "yes" : "no");

    renderer.setCatalog(nullptr);
    ASSERT_EQ(std::string(), library.catalog->close());
    ASSERT_EQ(std::string(), library.catalog->open(library.catalogPath));
    renderer.setCatalog(library.catalog.get());
    const Outcome reopened = renderOnce(renderer, library.imageId);
    ASSERT_TRUE(reopened.ready);
    EXPECT_EQ(2, renderer.renderCount()) << "a take unchanged across a catalog reopen is not rendered again";
    EXPECT_EQ(graded.jpeg, reopened.jpeg);

    renderer.setCatalog(nullptr);
    getApp()->setPhotoCatalog(std::shared_ptr<PhotoCatalog>());
}

TEST_F(ThumbnailRendererFixture, AChildThatFailsAtStartupReportsItsErrorInTheFailure)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }

    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([]() { return false; });
    renderer.setExtraWorkerArguments(QStringList() << QStringLiteral("--setting") << QStringLiteral("noSuchSetting=1"));
    renderer.setCatalog(library.catalog.get());

    const Outcome outcome = renderOnce(renderer, library.imageId);
    EXPECT_TRUE(outcome.failed);
    EXPECT_FALSE(outcome.ready);
    EXPECT_TRUE(outcome.error.contains(QStringLiteral("noSuchSetting"))) << outcome.error.toStdString();
    renderer.setCatalog(nullptr);
}

TEST_F(ThumbnailRendererFixture, TheChildStartsWithTheProductionArguments)
{
    const QString executable = PhotoThumbnailRenderer::locateWorkerExecutable();
    ASSERT_FALSE(executable.isEmpty());

    const QString serverName = QStringLiteral("natron-photo-thumbnails-test-%1").arg(QCoreApplication::applicationPid());
    QLocalServer::removeServer(serverName);
    QLocalServer server;
    ASSERT_TRUE(server.listen(serverName));

    QProcess child;
    child.setProcessEnvironment(PhotoThumbnailRenderer::workerEnvironment(QProcessEnvironment::systemEnvironment()));
    child.setStandardOutputFile(QProcess::nullDevice());
    const QStringList arguments = PhotoThumbnailRenderer::workerArguments(serverName, PhotoThumbnailRenderer::workerRenderThreads());
    EXPECT_TRUE(arguments.contains(QStringLiteral("renderThreads=%1").arg(PhotoThumbnailRenderer::workerRenderThreads())));
    EXPECT_TRUE(arguments.contains(QStringLiteral("maxRAMPercent=%1").arg(PhotoThumbnailRenderer::workerRamPercent(getSystemTotalRAM()))));
    child.start(executable, arguments);

    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    bool connected = false;
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(&server, &QLocalServer::newConnection, &loop, [&]() {
        connected = true;
        loop.quit();
    });
    QObject::connect(&child, &QProcess::finished, &loop, &QEventLoop::quit);
    timeout.start(120000);
    loop.exec();

    const QString childError = QString::fromUtf8(child.readAllStandardError());
    child.kill();
    child.waitForFinished(5000);
    EXPECT_TRUE(connected) << "the child did not start with the production arguments: " << childError.toStdString();
}

TEST(PhotoThumbnailRendererArguments, TheChildGetsASmallFixedCacheAndAFewThreads)
{
    const int threads = PhotoThumbnailRenderer::workerRenderThreads();
    EXPECT_GE(threads, 1);
    EXPECT_LE(threads, PhotoThumbnailRenderer::kMaxWorkerRenderThreads);
    EXPECT_EQ(4, PhotoThumbnailRenderer::kMaxWorkerRenderThreads);
    EXPECT_EQ(std::max(1, std::min(4, QThread::idealThreadCount() / 4)), threads) << "a quarter of the machine, at most four";

    const std::uint64_t mib = 1024ULL * 1024ULL;
    const std::uint64_t gib = 1024ULL * mib;
    EXPECT_EQ(256 * mib, PhotoThumbnailRenderer::kWorkerCacheBytes);
    EXPECT_EQ(25, PhotoThumbnailRenderer::workerRamPercent(gib));
    EXPECT_EQ(12, PhotoThumbnailRenderer::workerRamPercent(2 * gib));
    EXPECT_EQ(6, PhotoThumbnailRenderer::workerRamPercent(4 * gib));
    EXPECT_EQ(1, PhotoThumbnailRenderer::workerRamPercent(16 * gib));
    EXPECT_EQ(1, PhotoThumbnailRenderer::workerRamPercent(32 * gib)) << "the setting takes whole percents only";
    EXPECT_EQ(1, PhotoThumbnailRenderer::workerRamPercent(512 * gib));
    EXPECT_EQ(50, PhotoThumbnailRenderer::workerRamPercent(gib / 2));
    EXPECT_EQ(100, PhotoThumbnailRenderer::workerRamPercent(gib / 8));
    EXPECT_EQ(1, PhotoThumbnailRenderer::workerRamPercent(0));
    const std::uint64_t total = getSystemTotalRAM();
    if (total > 0) {
        EXPECT_LE(PhotoThumbnailRenderer::workerRamPercent(total) * total / 100, std::max(PhotoThumbnailRenderer::kWorkerCacheBytes, total / 100));
    }

    const QStringList arguments = PhotoThumbnailRenderer::workerArguments(QStringLiteral("server"), threads);
    const int renderThreads = arguments.indexOf(QStringLiteral("renderThreads=%1").arg(threads));
    ASSERT_GT(renderThreads, 0);
    EXPECT_EQ(QStringLiteral("--setting"), arguments[renderThreads - 1]);
    const int ram = arguments.indexOf(QStringLiteral("maxRAMPercent=%1").arg(PhotoThumbnailRenderer::workerRamPercent(total)));
    ASSERT_GT(ram, 0);
    EXPECT_EQ(QStringLiteral("--setting"), arguments[ram - 1]);

    QProcessEnvironment base;
    base.insert(QStringLiteral("HOME"), QStringLiteral("/home/someone"));
    base.insert(QStringLiteral("OMP_NUM_THREADS"), QStringLiteral("64"));
    const QProcessEnvironment environment = PhotoThumbnailRenderer::workerEnvironment(base);
    EXPECT_EQ(QStringLiteral("/home/someone"), environment.value(QStringLiteral("HOME"))) << "the rest of the environment is kept";
    EXPECT_EQ(QStringLiteral("off"), environment.value(QStringLiteral("NATRON_CACHE_DISK_TIER")));
    EXPECT_EQ(QStringLiteral("off"), environment.value(QStringLiteral("NATRON_GPU")));
    EXPECT_EQ(QString::number(threads), environment.value(QStringLiteral("OMP_NUM_THREADS"))) << "the parent's own value is replaced";
    EXPECT_EQ(QString::number(threads), environment.value(QStringLiteral("OPENIMAGEIO_THREADS")));
}

TEST_F(ThumbnailRendererFixture, CancellingEverythingKillsTheChildAndForgetsEveryRequest)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }

    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([]() { return false; });
    renderer.setCatalog(library.catalog.get());

    int reported = 0;
    int workerChanges = 0;
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailReady, [&](qlonglong, qlonglong, qlonglong, const QByteArray&) { ++reported; });
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailFailed, [&](qlonglong, qlonglong, const QString&) { ++reported; });
    QObject::connect(&renderer, &PhotoThumbnailRenderer::workerChanged, [&]() { ++workerChanges; });

    renderer.request(library.imageId, PhotoThumbnailRenderer::kDefaultTake);
    EXPECT_GE(renderer.pendingCount(), 1);
    ASSERT_TRUE(waitUntil([&]() { return renderer.jobsSent() >= 1 || reported > 0; }, 120000));
    ASSERT_EQ(0, reported) << "the take rendered before the work could be cancelled";
    const qint64 pid = renderer.workerPid();
    ASSERT_GT(pid, 0);
    EXPECT_GE(workerChanges, 1) << "starting the child is reported";
    const int changesBeforeCancel = workerChanges;

    renderer.cancelAll();
    EXPECT_FALSE(renderer.workerRunning());
    EXPECT_EQ(0, renderer.pendingCount());
    EXPECT_EQ(0, renderer.backgroundQueued());
    EXPECT_GT(workerChanges, changesBeforeCancel) << "ending the child is reported";
    EXPECT_TRUE(waitUntil([&]() { return !processExists(pid); }, 15000)) << "the child process " << pid << " is killed and reaped";
    EXPECT_FALSE(waitUntil([&]() { return reported > 0; }, 1000)) << "nothing is reported for the requests dropped";
    EXPECT_FALSE(renderer.workerRunning()) << "nothing left to do starts no child";
    QObject::disconnect(&renderer, nullptr, nullptr, nullptr);

    const Outcome visible = renderOnce(renderer, library.imageId);
    ASSERT_TRUE(visible.ready) << visible.error.toStdString();
    EXPECT_EQ(2, renderer.workerStartCount()) << "a later request starts a new child";

    renderer.setCatalog(nullptr);
}

TEST_F(ThumbnailRendererFixture, ATakeThatCannotLoadReportsItsErrorOncePerContent)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }
    {
        std::ofstream broken(library.image + ".v001.ntpz", std::ios::binary | std::ios::trunc);
        broken << "not a project";
    }

    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([]() { return false; });
    renderer.setCatalog(library.catalog.get());

    const Outcome first = renderOnce(renderer, library.imageId);
    EXPECT_TRUE(first.failed);
    EXPECT_FALSE(first.ready);
    EXPECT_FALSE(first.error.isEmpty());
    const int startsAfterFirst = renderer.workerStartCount();
    const int jobsAfterFirst = renderer.jobsSent();
    EXPECT_GT(jobsAfterFirst, 0);

    const Outcome second = renderOnce(renderer, library.imageId);
    EXPECT_TRUE(second.failed);
    EXPECT_EQ(first.error, second.error);
    EXPECT_EQ(startsAfterFirst, renderer.workerStartCount()) << "a known error starts no worker";
    EXPECT_EQ(jobsAfterFirst, renderer.jobsSent()) << "a known error sends no job";
    EXPECT_EQ(0, renderer.renderCount());
    renderer.setCatalog(nullptr);
}

TEST_F(ThumbnailRendererFixture, NoWorkerExistsUntilAThumbnailIsQueuedAndNoneAfterTheIdleTimeout)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }

    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([]() { return false; });
    renderer.setIdleTimeoutMs(1500);
    renderer.setCatalog(library.catalog.get());

    {
        QEventLoop loop;
        QTimer::singleShot(300, &loop, &QEventLoop::quit);
        loop.exec();
    }
    EXPECT_FALSE(renderer.workerRunning());
    EXPECT_EQ(0, renderer.workerStartCount());

    const Outcome rendered = renderOnce(renderer, library.imageId);
    ASSERT_TRUE(rendered.ready) << rendered.error.toStdString();
    EXPECT_EQ(1, renderer.workerStartCount());
    EXPECT_TRUE(renderer.workerRunning());
    const qint64 pid = renderer.workerPid();
    ASSERT_GT(pid, 0);
    EXPECT_TRUE(processExists(pid));

    EXPECT_TRUE(waitUntil([&]() { return !renderer.workerRunning(); }, 30000)) << "the worker ends after the idle timeout";
    EXPECT_EQ(1, renderer.workerStartCount());
    EXPECT_TRUE(waitUntil([&]() { return !processExists(pid); }, 15000)) << "the child process " << pid << " is gone and reaped";

    renderer.setCatalog(nullptr);
}

TEST_F(ThumbnailRendererFixture, AHeldCatalogIsLeftAloneUntilReleased)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }

    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([]() { return false; });
    renderer.setCatalog(library.catalog.get());
    renderer.holdCatalog(true);
    EXPECT_TRUE(renderer.catalogHeld());

    bool ready = false;
    QString failure;
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailReady, [&](qlonglong, qlonglong, qlonglong, const QByteArray&) { ready = true; });
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailFailed, [&](qlonglong, qlonglong, const QString& error) { failure = error; });
    renderer.request(library.imageId, PhotoThumbnailRenderer::kDefaultTake);
    EXPECT_FALSE(waitUntil([&]() { return ready || !failure.isEmpty() || renderer.workerStartCount() > 0; }, 1000));
    EXPECT_EQ(0, renderer.renderCount());

    renderer.holdCatalog(false);
    EXPECT_FALSE(renderer.catalogHeld());
    EXPECT_TRUE(waitUntil([&]() { return ready || !failure.isEmpty(); }, 120000));
    EXPECT_TRUE(ready) << failure.toStdString();
    EXPECT_EQ(1, renderer.renderCount());

    QObject::disconnect(&renderer, nullptr, nullptr, nullptr);
    renderer.setCatalog(nullptr);
}

TEST_F(ThumbnailRendererFixture, ARenderFinishedWhileTheCatalogIsHeldIsStoredOnRelease)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }
    std::string key;
    std::string keyError;
    ASSERT_TRUE(PhotoThumbnailRenderer::sourceKeyOfFile(library.image + ".v001.ntpz", &key, &keyError)) << keyError;
    std::vector<PhotoCatalog::TakeRow> takes;
    ASSERT_EQ(std::string(), library.catalog->takesOfImage(library.imageId, &takes));
    ASSERT_EQ(1u, takes.size());
    const std::int64_t takeId = takes[0].id;
    const auto storedKey = [&]() {
        PhotoCatalog::ThumbnailData stored;
        bool found = false;
        const std::string error = library.catalog->thumbnail(library.imageId, takeId, PhotoThumbnailRenderer::kLongEdge, &stored, &found);
        return error.empty() && found ? stored.sourceKey : std::string();
    };

    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([]() { return false; });
    renderer.setCatalog(library.catalog.get());

    Outcome outcome;
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailReady, [&](qlonglong, qlonglong, qlonglong, const QByteArray& jpeg) {
        outcome.ready = true;
        outcome.jpeg = jpeg;
    });
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailFailed, [&](qlonglong, qlonglong, const QString& error) {
        outcome.failed = true;
        outcome.error = error;
    });

    renderer.request(library.imageId, PhotoThumbnailRenderer::kDefaultTake);
    ASSERT_TRUE(waitUntil([&]() { return renderer.jobsSent() >= 1 || outcome.ready || outcome.failed; }, 120000));
    ASSERT_FALSE(outcome.ready) << "the take rendered before the catalog could be held";
    ASSERT_FALSE(outcome.failed) << outcome.error.toStdString();
    renderer.holdCatalog(true);

    ASSERT_TRUE(waitUntil([&]() { return outcome.ready || outcome.failed; }, 120000));
    ASSERT_TRUE(outcome.ready) << outcome.error.toStdString();
    EXPECT_EQ(1, renderer.renderCount());
    EXPECT_FALSE(waitUntil([&]() { return storedKey() == key; }, 1000)) << "the render is stored while the catalog is held";

    renderer.holdCatalog(false);
    EXPECT_TRUE(waitUntil([&]() { return storedKey() == key; }, 10000)) << "the held render is stored once the catalog is released";

    const Outcome again = renderOnce(renderer, library.imageId);
    ASSERT_TRUE(again.ready) << again.error.toStdString();
    EXPECT_EQ(1, renderer.renderCount()) << "the stored render answers the next request";

    QObject::disconnect(&renderer, nullptr, nullptr, nullptr);
    renderer.setCatalog(nullptr);
}

TEST_F(ThumbnailRendererFixture, AChildKilledMidRenderIsReplacedAndTheTakeRendered)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }

    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([]() { return false; });
    renderer.setCatalog(library.catalog.get());

    Outcome outcome;
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailReady, [&](qlonglong, qlonglong, qlonglong, const QByteArray& jpeg) {
        outcome.ready = true;
        outcome.jpeg = jpeg;
    });
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailFailed, [&](qlonglong, qlonglong, const QString& error) {
        outcome.failed = true;
        outcome.error = error;
    });

    renderer.request(library.imageId, PhotoThumbnailRenderer::kDefaultTake);
    ASSERT_TRUE(waitUntil([&]() { return renderer.jobsSent() >= 1 || outcome.ready || outcome.failed; }, 120000));
    ASSERT_FALSE(outcome.ready) << "the take rendered before the child could be killed";
    ASSERT_FALSE(outcome.failed) << outcome.error.toStdString();
    const qint64 pid = renderer.workerPid();
    ASSERT_GT(pid, 0);
    ASSERT_EQ(0, ::kill(static_cast<pid_t>(pid), SIGKILL));

    EXPECT_TRUE(waitUntil([&]() { return outcome.ready || outcome.failed; }, 120000));
    EXPECT_TRUE(outcome.ready) << outcome.error.toStdString();
    EXPECT_FALSE(outcome.failed) << "one death is not held against the take";
    EXPECT_EQ(2, renderer.workerStartCount());
    EXPECT_EQ(2, renderer.jobsSent());
    EXPECT_EQ(1, renderer.renderCount());
    EXPECT_GT(meanLuma(outcome.jpeg), 0.);

    QObject::disconnect(&renderer, nullptr, nullptr, nullptr);
    renderer.setCatalog(nullptr);
}

TEST_F(ThumbnailRendererFixture, ATakeResavedWhileItRendersIsRenderedAgain)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }
    getApp()->setPhotoCatalog(library.catalog);

    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([]() { return false; });
    renderer.setCatalog(library.catalog.get());

    std::vector<QByteArray> ready;
    QString failure;
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailReady, [&](qlonglong, qlonglong, qlonglong, const QByteArray& jpeg) {
        ready.push_back(jpeg);
    });
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailFailed, [&](qlonglong, qlonglong, const QString& error) {
        failure = error;
    });

    renderer.request(library.imageId, PhotoThumbnailRenderer::kDefaultTake);
    ASSERT_TRUE(waitUntil([&]() { return renderer.jobsSent() >= 1 || !ready.empty() || !failure.isEmpty(); }, 120000));
    ASSERT_TRUE(failure.isEmpty()) << failure.toStdString();

    halveExposure(library);
    if (HasFatalFailure()) {
        QObject::disconnect(&renderer, nullptr, nullptr, nullptr);
        renderer.setCatalog(nullptr);
        getApp()->setPhotoCatalog(std::shared_ptr<PhotoCatalog>());

        return;
    }
    // What the Library asks when a take's row changes; the first render may still be running.
    renderer.request(library.imageId, PhotoThumbnailRenderer::kDefaultTake);

    EXPECT_TRUE(waitUntil([&]() { return ready.size() >= 2 || !failure.isEmpty(); }, 240000));
    EXPECT_TRUE(failure.isEmpty()) << failure.toStdString();
    ASSERT_EQ(2u, ready.size()) << "the request made during the render is served once it ends";
    EXPECT_EQ(2, renderer.renderCount());
    // The source is a flat 128 grey; the re-saved take halves it.
    EXPECT_LT(meanLuma(ready.back()), 118.) << "graph saved with the Grade: " << savedGraph;

    QObject::disconnect(&renderer, nullptr, nullptr, nullptr);
    renderer.setCatalog(nullptr);
    getApp()->setPhotoCatalog(std::shared_ptr<PhotoCatalog>());
}

TEST_F(ThumbnailRendererFixture, ARawTakeThumbnailNeverWritesItsBake)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string folder = std::filesystem::canonical(dir.path().toStdString()).string();
    const std::string image = folder + "/" + bayerFixture().file;
    std::error_code ec;
    ASSERT_TRUE(std::filesystem::copy_file(bayerFixture().path(), image, ec)) << ec.message();
    TakeName created;
    ASSERT_EQ(std::string(), createTake(image, "", std::string(), &created));

    const std::string thumbnail = folder + "/thumbnail.jpg";
    ASSERT_EQ(std::string(), renderTakeThumbnail(created.format(), 64, thumbnail));
    EXPECT_TRUE(QFileInfo::exists(QString::fromStdString(thumbnail)));

    EXPECT_FALSE(std::filesystem::exists(bakeFileFor(created)));
    const std::string suffix = kPhotoBakeSuffix;
    for (std::filesystem::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        EXPECT_FALSE(name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) << it->path().string();
    }
}

// The grey source goes through the take's Read into the working space; the thumbnail must then
// show it as the Viewer does, through the project's display and view, not as a file colourspace.
TEST_F(ThumbnailRendererFixture, TheThumbnailShowsTheTakeThroughTheViewersDisplayTransform)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }

    const std::string thumbnail = std::filesystem::canonical(dir.path().toStdString()).string() + "/thumbnail.jpg";
    ASSERT_EQ(std::string(), renderTakeThumbnail(library.image + ".v001.ntpz", 64, thumbnail));

    const ProjectPtr project = getApp()->getProject();
    const ProjectColorManagementPtr colorManagement = project->getColorManagement();
    ASSERT_TRUE(colorManagement != nullptr);
    const std::string working = project->getWorkingColorSpace();

    std::unique_ptr<OIIO::ImageInput> source = OIIO::ImageInput::open(library.image);
    ASSERT_TRUE(source != nullptr);
    const std::string inputSpace = IoColorSpace::defaultInputSpace(*project, library.image, source->spec());
    source->close();
    float rgb[3] = { 128.f / 255.f, 128.f / 255.f, 128.f / 255.f };
    OCIO_NAMESPACE::ConstCPUProcessorRcPtr toWorking;
    std::string error;
    ASSERT_TRUE(IoColorSpace::toWorkingProcessor(*project, inputSpace, working, {}, &toWorking, &error)) << error;
    if (toWorking) {
        toWorking->applyRGB(rgb);
    }

    std::string display;
    std::string view;
    project->getDefaultDisplayView(&display, &view);
    const std::vector<std::string> displays = colorManagement->getDisplays();
    if (std::find(displays.begin(), displays.end(), display) == displays.end()) {
        display = colorManagement->getDefaultDisplay();
    }
    const std::vector<std::string> views = colorManagement->getViews(display);
    if (std::find(views.begin(), views.end(), view) == views.end()) {
        view = colorManagement->getDefaultView(display);
    }
    const ProjectColorManagement::DisplayProcessorPtr shown = colorManagement->getDisplayProcessor(working, display, view, std::string(), &error);
    ASSERT_TRUE(shown != nullptr) << error;
    ASSERT_TRUE(shown->cpu != nullptr);
    shown->cpu->applyRGB(rgb);

    QImage image;
    ASSERT_TRUE(image.load(QString::fromStdString(thumbnail)));
    ASSERT_GT(image.width(), 0);
    const QRgb centre = image.pixel(image.width() / 2, image.height() / 2);
    const int got[3] = { qRed(centre), qGreen(centre), qBlue(centre) };
    for (int c = 0; c < 3; ++c) {
        const int expected = (int)std::lround(std::min(std::max(rgb[c], 0.f), 1.f) * 255.f);
        EXPECT_NEAR(expected, got[c], 3) << "channel " << c << " through display '" << display << "' view '" << view
                                         << "' from working space '" << working << "' (input space '" << inputSpace << "')";
    }
}

// Nodes of the OpenImageIO plugins reset both pools to the machine's size as they are made, so
// a cap set before the take loads would not hold for its render.
TEST_F(ThumbnailRendererFixture, TheRenderCapsOpenImageIOThreadsOnceTheTakeGraphIsMade)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }

    int threads = 0;
    int exrThreads = 0;
    ASSERT_TRUE(OIIO::getattribute("threads", threads));
    ASSERT_TRUE(OIIO::getattribute("exr_threads", exrThreads));
    OIIO::attribute("threads", 0);
    OIIO::attribute("exr_threads", 0);

    const std::string thumbnail = std::filesystem::canonical(dir.path().toStdString()).string() + "/thumbnail.jpg";
    const std::string error = renderTakeThumbnail(library.image + ".v001.ntpz", 64, thumbnail, 2);
    int cappedThreads = 0;
    int cappedExrThreads = 0;
    OIIO::getattribute("threads", cappedThreads);
    OIIO::getattribute("exr_threads", cappedExrThreads);
    OIIO::attribute("threads", threads);
    OIIO::attribute("exr_threads", exrThreads);

    ASSERT_EQ(std::string(), error);
    EXPECT_EQ(2, cappedThreads);
    EXPECT_EQ(2, cappedExrThreads);
}

TEST_F(ThumbnailRendererFixture, TheChildsImageCacheHoldsAFixedBudgetWhateverTheMachinesRAM)
{
    const U64 previous = appPTR->getApplicationsCachesMaximumMemoryBytes();
    ASSERT_GT(previous, 0U);
    const std::uint64_t gib = 1024ULL * 1024ULL * 1024ULL;
    for (const std::uint64_t total : { 64 * gib, 512 * gib }) {
        appPTR->setApplicationsCachesMaximumMemoryBytes(total * PhotoThumbnailRenderer::workerRamPercent(total) / 100);
        EXPECT_GT(appPTR->getApplicationsCachesMaximumMemoryBytes(), PhotoThumbnailRenderer::kWorkerCacheBytes)
            << "a whole percent of " << total / gib << " GiB is above the budget";
        applyWorkerCacheBudget();
        EXPECT_EQ(PhotoThumbnailRenderer::kWorkerCacheBytes, appPTR->getApplicationsCachesMaximumMemoryBytes());
    }
    appPTR->setApplicationsCachesMaximumMemoryBytes(previous);
}

TEST_F(ThumbnailRendererFixture, AVisibleRequestIsServedBeforeWaitingBackgroundRequests)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }
    std::vector<PhotoCatalog::TakeRow> takes;
    ASSERT_EQ(std::string(), library.catalog->takesOfImage(library.imageId, &takes));
    ASSERT_EQ(1u, takes.size());
    const std::int64_t takeId = takes[0].id;

    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([]() { return false; });
    renderer.setCatalog(library.catalog.get());

    std::vector<qlonglong> readyOrder;
    QString failure;
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailReady, [&](qlonglong, qlonglong requestedTakeId, qlonglong, const QByteArray&) {
        readyOrder.push_back(requestedTakeId);
    });
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailFailed, [&](qlonglong, qlonglong, const QString& error) { failure = error; });

    // Held, nothing is served, so both requests wait together.
    renderer.holdCatalog(true);
    renderer.requestBackground(library.imageId, takeId);
    renderer.requestBackground(library.imageId, takeId);
    EXPECT_EQ(1, renderer.backgroundQueued()) << "a second background request for the same take is dropped";
    renderer.request(library.imageId, PhotoThumbnailRenderer::kDefaultTake);
    renderer.holdCatalog(false);

    EXPECT_TRUE(waitUntil([&]() { return readyOrder.size() >= 2 || !failure.isEmpty(); }, 240000));
    EXPECT_TRUE(failure.isEmpty()) << failure.toStdString();
    ASSERT_EQ(2u, readyOrder.size());
    EXPECT_EQ(PhotoThumbnailRenderer::kDefaultTake, readyOrder[0]) << "the visible request is served first";
    EXPECT_EQ(takeId, readyOrder[1]);
    EXPECT_EQ(1, renderer.renderCount()) << "the background request is answered from the visible render";
    EXPECT_EQ(0, renderer.backgroundQueued());

    QObject::disconnect(&renderer, nullptr, nullptr, nullptr);
    renderer.setCatalog(nullptr);
}

TEST_F(ThumbnailRendererFixture, BackgroundRequestsAreIgnoredWhileBackgroundWorkIsOff)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }

    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([]() { return false; });
    renderer.setCatalog(library.catalog.get());
    renderer.setBackgroundEnabled(false);
    EXPECT_FALSE(renderer.backgroundEnabled());

    bool answered = false;
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailReady, [&](qlonglong, qlonglong, qlonglong, const QByteArray&) { answered = true; });
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailFailed, [&](qlonglong, qlonglong, const QString&) { answered = true; });

    renderer.requestBackground(library.imageId, PhotoThumbnailRenderer::kDefaultTake);
    EXPECT_EQ(0, renderer.backgroundQueued());
    EXPECT_FALSE(waitUntil([&]() { return answered || renderer.workerStartCount() > 0; }, 1000));
    EXPECT_EQ(0, renderer.jobsSent());

    QObject::disconnect(&renderer, nullptr, nullptr, nullptr);
    renderer.setCatalog(nullptr);
}

TEST_F(ThumbnailRendererFixture, ClearingTheBackgroundEndsItsRenderSilentlyAndVisibleRequestsStillRender)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }

    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([]() { return false; });
    renderer.setCatalog(library.catalog.get());

    Outcome background;
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailReady, [&](qlonglong, qlonglong, qlonglong, const QByteArray& jpeg) {
        background.ready = true;
        background.jpeg = jpeg;
    });
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailFailed, [&](qlonglong, qlonglong, const QString& error) {
        background.failed = true;
        background.error = error;
    });

    renderer.requestBackground(library.imageId, PhotoThumbnailRenderer::kDefaultTake);
    ASSERT_TRUE(waitUntil([&]() { return renderer.jobsSent() >= 1 || background.ready || background.failed; }, 120000));
    ASSERT_FALSE(background.ready) << "the take rendered before the background work could be cleared";
    ASSERT_FALSE(background.failed) << background.error.toStdString();
    const qint64 pid = renderer.workerPid();
    ASSERT_GT(pid, 0);

    renderer.clearBackground();
    EXPECT_FALSE(renderer.workerRunning());
    EXPECT_EQ(0, renderer.backgroundQueued());
    EXPECT_TRUE(waitUntil([&]() { return !processExists(pid); }, 15000)) << "the child process " << pid << " is gone and reaped";
    EXPECT_FALSE(waitUntil([&]() { return background.ready || background.failed; }, 1000)) << background.error.toStdString();
    EXPECT_EQ(0, renderer.renderCount());
    QObject::disconnect(&renderer, nullptr, nullptr, nullptr);

    const Outcome visible = renderOnce(renderer, library.imageId);
    ASSERT_TRUE(visible.ready) << visible.error.toStdString();
    EXPECT_EQ(1, renderer.renderCount());
    EXPECT_EQ(2, renderer.workerStartCount());

    renderer.setCatalog(nullptr);
}

TEST_F(ThumbnailRendererFixture, AVisibleRequestTakesTheChildFromABackgroundRender)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }
    ASSERT_EQ(std::string(), createTake(*library.catalog, library.imageId, "b", std::string(), nullptr));
    std::vector<PhotoCatalog::TakeRow> takes;
    ASSERT_EQ(std::string(), library.catalog->takesOfImage(library.imageId, &takes));
    std::int64_t takeB = 0;
    for (const PhotoCatalog::TakeRow& take : takes) {
        if (take.name == "b") {
            takeB = take.id;
        }
    }
    ASSERT_NE(0, takeB);

    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([]() { return false; });
    renderer.setPreemptGraceMs(0);
    renderer.setCatalog(library.catalog.get());

    std::vector<qlonglong> readyOrder;
    int visibleThreads = 0;
    int visibleWorkerThreads = 0;
    int backgroundWorkerThreads = 0;
    QString failure;
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailReady, [&](qlonglong, qlonglong requestedTakeId, qlonglong, const QByteArray&) {
        readyOrder.push_back(requestedTakeId);
        if (requestedTakeId == PhotoThumbnailRenderer::kDefaultTake) {
            visibleThreads = renderer.lastJobThreads();
            visibleWorkerThreads = renderer.lastWorkerThreads();
        } else {
            backgroundWorkerThreads = renderer.lastWorkerThreads();
        }
    });
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailFailed, [&](qlonglong, qlonglong, const QString& error) { failure = error; });

    renderer.requestBackground(library.imageId, takeB);
    ASSERT_TRUE(waitUntil([&]() { return renderer.jobsSent() >= 1 || !readyOrder.empty() || !failure.isEmpty(); }, 120000));
    ASSERT_TRUE(readyOrder.empty()) << "the background take rendered before a visible request could arrive";
    ASSERT_TRUE(failure.isEmpty()) << failure.toStdString();
    EXPECT_EQ(1, renderer.lastJobThreads()) << "a background job renders on one thread";
    const qint64 backgroundPid = renderer.workerPid();
    ASSERT_GT(backgroundPid, 0);

    renderer.request(library.imageId, PhotoThumbnailRenderer::kDefaultTake);
    EXPECT_TRUE(waitUntil([&]() { return readyOrder.size() >= 2 || !failure.isEmpty(); }, 240000));
    EXPECT_TRUE(failure.isEmpty()) << failure.toStdString();
    ASSERT_EQ(2u, readyOrder.size());
    EXPECT_EQ(PhotoThumbnailRenderer::kDefaultTake, readyOrder[0]) << "the visible request does not wait for the background render";
    EXPECT_EQ(takeB, readyOrder[1]) << "the interrupted background request is served afterwards";
    EXPECT_EQ(PhotoThumbnailRenderer::workerRenderThreads(), visibleThreads);
    EXPECT_EQ(PhotoThumbnailRenderer::workerRenderThreads(), visibleWorkerThreads) << "the child's thread pool follows the visible job";
    EXPECT_EQ(1, backgroundWorkerThreads) << "the child's thread pool follows the background job";
    EXPECT_GE(renderer.workerStartCount(), 2) << "the background render's child was ended";
    EXPECT_TRUE(waitUntil([&]() { return !processExists(backgroundPid); }, 15000)) << "the interrupted child " << backgroundPid << " is gone";
    EXPECT_EQ(0, renderer.backgroundQueued());

    QObject::disconnect(&renderer, nullptr, nullptr, nullptr);
    renderer.setCatalog(nullptr);
}

TEST_F(ThumbnailRendererFixture, ABackgroundRenderPreemptedTwiceIsLeftToFinish)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }
    for (const char* name : { "b", "c", "d" }) {
        ASSERT_EQ(std::string(), createTake(*library.catalog, library.imageId, name, std::string(), nullptr));
    }
    std::vector<PhotoCatalog::TakeRow> takes;
    ASSERT_EQ(std::string(), library.catalog->takesOfImage(library.imageId, &takes));
    std::int64_t takeB = 0;
    std::int64_t takeC = 0;
    std::int64_t takeD = 0;
    for (const PhotoCatalog::TakeRow& take : takes) {
        if (take.name == "b") {
            takeB = take.id;
        } else if (take.name == "c") {
            takeC = take.id;
        } else if (take.name == "d") {
            takeD = take.id;
        }
    }
    ASSERT_NE(0, takeB);
    ASSERT_NE(0, takeC);
    ASSERT_NE(0, takeD);

    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([]() { return false; });
    renderer.setPreemptGraceMs(0);
    renderer.setCatalog(library.catalog.get());

    std::vector<qlonglong> readyOrder;
    QString failure;
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailReady, [&](qlonglong, qlonglong requestedTakeId, qlonglong, const QByteArray&) { readyOrder.push_back(requestedTakeId); });
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailFailed, [&](qlonglong, qlonglong, const QString& error) { failure = error; });
    const auto isReady = [&](qlonglong takeId) { return std::find(readyOrder.begin(), readyOrder.end(), takeId) != readyOrder.end(); };

    renderer.requestBackground(library.imageId, takeB);
    const std::int64_t visible[] = { PhotoThumbnailRenderer::kDefaultTake, takeC, takeD };
    for (int burst = 0; burst < 3; ++burst) {
        const int backgroundJob = 2 * burst + 1;
        ASSERT_TRUE(waitUntil([&]() { return (renderer.backgroundActive() && renderer.jobsSent() >= backgroundJob) || isReady(takeB) || !failure.isEmpty(); }, 240000));
        ASSERT_TRUE(failure.isEmpty()) << failure.toStdString();
        ASSERT_FALSE(isReady(takeB)) << "the background take rendered before visible burst " << burst << " could arrive";
        renderer.request(library.imageId, visible[burst]);
        if (burst < 2) {
            ASSERT_TRUE(waitUntil([&]() { return isReady(visible[burst]) || !failure.isEmpty(); }, 240000));
            ASSERT_FALSE(isReady(takeB)) << "visible burst " << burst << " preempted the background render";
        }
    }
    EXPECT_TRUE(waitUntil([&]() { return readyOrder.size() >= 4 || !failure.isEmpty(); }, 240000));
    EXPECT_TRUE(failure.isEmpty()) << failure.toStdString();
    ASSERT_EQ(4u, readyOrder.size());
    EXPECT_EQ(takeB, readyOrder[2]) << "after two preemptions the background render finishes first";
    EXPECT_EQ(takeD, readyOrder[3]);
    EXPECT_EQ(0, renderer.backgroundQueued());

    QObject::disconnect(&renderer, nullptr, nullptr, nullptr);
    renderer.setCatalog(nullptr);
}

TEST_F(ThumbnailRendererFixture, TheChildRunsAtTheLowestPriority)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }

    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([]() { return false; });
    renderer.setCatalog(library.catalog.get());

    renderer.requestBackground(library.imageId, PhotoThumbnailRenderer::kDefaultTake);
    ASSERT_TRUE(waitUntil([&]() { return renderer.jobsSent() >= 1 || renderer.renderCount() > 0; }, 120000));
    const qint64 pid = renderer.workerPid();
    ASSERT_GT(pid, 0);
    EXPECT_EQ("19", procStatField(pid, 19)) << "nice value of the child " << pid;
    const int ioprioWhoProcess = 1;
    const int ioprioClassShift = 13;
    const int ioprioClassIdle = 3;
    const long ioPriority = ::syscall(SYS_ioprio_get, ioprioWhoProcess, static_cast<int>(pid));
    ASSERT_GE(ioPriority, 0) << "I/O priority of the child " << pid;
    EXPECT_EQ(ioprioClassIdle, static_cast<int>(ioPriority >> ioprioClassShift)) << "I/O class of the child " << pid;

    renderer.setCatalog(nullptr);
}

TEST_F(ThumbnailRendererFixture, ABusyViewerStopsABackgroundRenderAndClearingEndsTheStoppedChild)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }

    // Dispatch asks once before it starts the child; every later ask, from the viewer poll, finds the
    // viewer busy. The first poll then stops the child before it can connect, let alone finish a take.
    int busyChecks = 0;
    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([&]() { return ++busyChecks > 1; });
    renderer.setCatalog(library.catalog.get());

    Outcome outcome;
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailReady, [&](qlonglong, qlonglong, qlonglong, const QByteArray&) { outcome.ready = true; });
    QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailFailed, [&](qlonglong, qlonglong, const QString& error) {
        outcome.failed = true;
        outcome.error = error;
    });

    renderer.requestBackground(library.imageId, PhotoThumbnailRenderer::kDefaultTake);
    ASSERT_TRUE(waitUntil([&]() { return renderer.workerPid() > 0 || outcome.ready || outcome.failed; }, 120000));
    ASSERT_FALSE(outcome.failed) << outcome.error.toStdString();
    const qint64 pid = renderer.workerPid();
    ASSERT_GT(pid, 0);

    EXPECT_TRUE(waitUntil([&]() { return procStatField(pid, 3) == "T" || outcome.ready; }, 10000));
    ASSERT_FALSE(outcome.ready) << "the take rendered before the child was stopped";
    EXPECT_EQ("T", procStatField(pid, 3)) << "state of the child " << pid;

    renderer.clearBackground();
    EXPECT_FALSE(renderer.workerRunning());
    EXPECT_TRUE(waitUntil([&]() { return !processExists(pid); }, 15000)) << "the stopped child " << pid << " is gone and reaped";
    EXPECT_FALSE(outcome.failed) << outcome.error.toStdString();
    EXPECT_FALSE(outcome.ready);

    QObject::disconnect(&renderer, nullptr, nullptr, nullptr);
    renderer.setCatalog(nullptr);
}

// The helper side of AChildDiesWhenItsParentIsKilled: owns a renderer whose child has taken a job,
// writes the child's pid and waits to be killed.
TEST_F(ThumbnailRendererOrphanHelper, OwnsARendererUntilKilled)
{
    const char* const pidFile = std::getenv(kOrphanPidFileEnv);
    if (!pidFile || !pidFile[0]) {
        std::printf("Only runs as the helper of ThumbnailRendererLifetime.AChildDiesWhenItsParentIsKilled.\n");

        return;
    }
    // A killing test that fails before it kills this helper must not leave it waiting.
    ::prctl(PR_SET_PDEATHSIG, SIGKILL);
    // Inside the killing test's folder, which it removes: this process never gets to clean up.
    QTemporaryDir dir(QFileInfo(QString::fromUtf8(pidFile)).absolutePath() + QStringLiteral("/libraryXXXXXX"));
    ASSERT_TRUE(dir.isValid());
    Library library;
    makeLibrary(dir, &library);
    if (HasFatalFailure()) {
        return;
    }

    PhotoThumbnailRenderer renderer;
    renderer.setBusyCheck([]() { return false; });
    renderer.setIdleTimeoutMs(10 * 60 * 1000);
    renderer.setCatalog(library.catalog.get());
    renderer.requestBackground(library.imageId, PhotoThumbnailRenderer::kDefaultTake);
    ASSERT_TRUE(waitUntil([&]() { return renderer.jobsSent() >= 1 || renderer.renderCount() > 0; }, 120000));
    const qint64 pid = renderer.workerPid();
    ASSERT_GT(pid, 0);

    // Written aside and moved over the pid file, so the killing test never reads a half-written pid.
    const std::string partial = std::string(pidFile) + ".partial";
    {
        std::ofstream out(partial);
        out << pid << "\n";
    }
    ASSERT_EQ(0, std::rename(partial.c_str(), pidFile));
    waitUntil([]() { return false; }, 10 * 60 * 1000);
}

TEST_F(ThumbnailRendererLifetime, AChildDiesWhenItsParentIsKilled)
{
    QTemporaryDir scratch;
    ASSERT_TRUE(scratch.isValid());

    // Two helpers at once, the second's child stopped as it is while a viewer renders.
    const bool stoppedChild[] = { false, true };
    std::vector<std::unique_ptr<QProcess>> helpers;
    std::vector<QString> pidFiles;
    for (int i = 0; i < 2; ++i) {
        const QString folder = scratch.filePath(QStringLiteral("helper%1").arg(i));
        ASSERT_TRUE(QDir().mkpath(folder));
        pidFiles.push_back(folder + QStringLiteral("/worker.pid"));
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QString::fromUtf8(kOrphanPidFileEnv), pidFiles.back());
        helpers.emplace_back(new QProcess);
        helpers.back()->setProcessEnvironment(environment);
        helpers.back()->setProcessChannelMode(QProcess::ForwardedChannels);
        helpers.back()->start(QCoreApplication::applicationFilePath(), { QStringLiteral("--gtest_filter=ThumbnailRendererOrphanHelper.*") });
        ASSERT_TRUE(helpers.back()->waitForStarted(30000));
    }

    qint64 pids[2] = { 0, 0 };
    const auto helpersReady = [&]() {
        bool ready = true;
        for (int i = 0; i < 2; ++i) {
            pids[i] = readPidFile(pidFiles[i]);
            ready = ready && (pids[i] > 0 || helpers[i]->state() == QProcess::NotRunning);
        }

        return ready;
    };
    ASSERT_TRUE(waitUntil(helpersReady, 200000)) << "the helpers' renderers did not start their children";
    for (int i = 0; i < 2; ++i) {
        ASSERT_GT(pids[i], 0) << "helper " << i << " ended before its renderer's child took a job";
        ASSERT_TRUE(processExists(pids[i]));
    }

    ASSERT_EQ(0, ::kill(static_cast<pid_t>(pids[1]), SIGSTOP));
    EXPECT_TRUE(waitUntil([&]() { return procStatField(pids[1], 3) == "T"; }, 5000)) << "state of the child " << pids[1];

    for (const std::unique_ptr<QProcess>& helper : helpers) {
        helper->kill();
    }
    for (const std::unique_ptr<QProcess>& helper : helpers) {
        EXPECT_TRUE(helper->waitForFinished(10000));
    }
    for (int i = 0; i < 2; ++i) {
        EXPECT_TRUE(waitUntil([&]() { return processEnded(pids[i]); }, 2000))
            << "the " << (stoppedChild[i] ? "stopped" : "running") << " child " << pids[i] << " outlived its killed parent";
        if (!processEnded(pids[i])) {
            ::kill(static_cast<pid_t>(pids[i]), SIGKILL);
        }
    }
}
