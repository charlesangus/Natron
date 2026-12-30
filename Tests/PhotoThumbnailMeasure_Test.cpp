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
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QByteArray>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QObject>
#include <QString>
#include <QTemporaryDir>
#include <QTimer>

#include "BaseTest.h"
#include "Native/RawFixtures.h"

#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Photo/PhotoTakes.h"
#include "Engine/Photo/PhotoThumbnailRenderer.h"

NATRON_NAMESPACE_USING

namespace {
class PhotoThumbnailMeasure : public BaseTest {
protected:
    struct Image {
        std::int64_t imageId = 0;
        std::int64_t mainTake = 0;
        std::int64_t takeB = 0;
        std::int64_t takeC = 0;
        std::int64_t takeD = 0;
    };

    void addImage(const std::string& folder, const RawFixture& fixture, Image* out)
    {
        const std::string path = folder + "/" + fixture.file;
        std::error_code ec;
        ASSERT_TRUE(std::filesystem::copy_file(fixture.path(), path, ec)) << ec.message();
        {
            PhotoCatalog::ImageWriter writer(*catalog);
            ASSERT_EQ(std::string(), writer.error());
            PhotoCatalog::ImageRecord record;
            record.folder = folder;
            record.filename = fixture.file;
            bool inserted = false;
            ASSERT_EQ(std::string(), writer.begin());
            ASSERT_EQ(std::string(), writer.insert(record, &inserted));
            ASSERT_EQ(std::string(), writer.commit());
            ASSERT_TRUE(inserted);
        }
        ASSERT_EQ(std::string(), catalog->imageIdForPath(path, &out->imageId));
        ASSERT_NE(0, out->imageId);
        for (const char* name : { "", "b", "c", "d" }) {
            ASSERT_EQ(std::string(), createTake(*catalog, out->imageId, name, std::string(), nullptr)) << fixture.file << " take '" << name << "'";
        }
        std::vector<PhotoCatalog::TakeRow> takes;
        ASSERT_EQ(std::string(), catalog->takesOfImage(out->imageId, &takes));
        for (const PhotoCatalog::TakeRow& take : takes) {
            if (take.name.empty()) {
                out->mainTake = take.id;
            } else if (take.name == "b") {
                out->takeB = take.id;
            } else if (take.name == "c") {
                out->takeC = take.id;
            } else if (take.name == "d") {
                out->takeD = take.id;
            }
        }
        ASSERT_NE(0, out->mainTake);
        ASSERT_NE(0, out->takeB);
        ASSERT_NE(0, out->takeC);
        ASSERT_NE(0, out->takeD);
    }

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

    // The child's peak resident set, from VmHWM in /proc/<pid>/status; -1 when it cannot be read.
    static long long peakRssKb(qint64 pid)
    {
        std::ifstream status("/proc/" + std::to_string(pid) + "/status");
        std::string key;
        while (status >> key) {
            if (key == "VmHWM:") {
                long long kb = -1;
                status >> kb;

                return kb;
            }
            std::string rest;
            std::getline(status, rest);
        }

        return -1;
    }

    static void report(const std::string& name, long long value, const char* unit)
    {
        std::printf("THUMBNAIL_MEASURE %s %lld %s\n", name.c_str(), value, unit);
        std::fflush(stdout);
    }

    std::shared_ptr<PhotoCatalog> catalog;
};

struct Answers {
    std::vector<qlonglong> ready;
    QString failure;

    bool has(qlonglong requestedTakeId) const
    {
        return std::find(ready.begin(), ready.end(), requestedTakeId) != ready.end();
    }
};
} // namespace

// Prints the time and the child's peak memory of raw take thumbnails, one THUMBNAIL_MEASURE line per
// number, for comparing builds by hand. It returns at once unless NATRON_THUMBNAIL_MEASURE is set, rather
// than being DISABLED_, because ctest only registers suites that list an enabled test. Run with nothing
// else on the machine.
TEST_F(PhotoThumbnailMeasure, MeasuresThumbnailTimeAndPeakRss)
{
    if (!std::getenv("NATRON_THUMBNAIL_MEASURE")) {
        return;
    }
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string folder = std::filesystem::canonical(dir.path().toStdString()).string();
    catalog.reset(new PhotoCatalog);
    ASSERT_EQ(std::string(), catalog->create(folder + "/lib" + PhotoCatalog::extension()));

    struct Measured {
        const RawFixture* fixture;
        const char* label;
        Image image;
    };
    Measured measured[] = { { &bayerFixture(), "cr2", Image() }, { &xtransFixture(), "raf", Image() } };
    for (Measured& m : measured) {
        addImage(folder, *m.fixture, &m.image);
        if (HasFatalFailure()) {
            return;
        }
    }

    const int timeoutMs = 10 * 60 * 1000;
    for (Measured& m : measured) {
        const std::string label = m.label;
        PhotoThumbnailRenderer renderer;
        renderer.setBusyCheck([]() { return false; });
        renderer.setIdleTimeoutMs(60 * 60 * 1000);
        renderer.setCatalog(catalog.get());
        Answers answers;
        QElapsedTimer clock;
        std::vector<std::pair<qlonglong, qint64>> readyAt;
        QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailReady, [&](qlonglong, qlonglong requestedTakeId, qlonglong, const QByteArray&) {
            answers.ready.push_back(requestedTakeId);
            readyAt.emplace_back(requestedTakeId, clock.elapsed());
        });
        QObject::connect(&renderer, &PhotoThumbnailRenderer::thumbnailFailed, [&](qlonglong, qlonglong, const QString& error) { answers.failure = error; });
        const auto timeOf = [&](qlonglong takeId) -> qint64 {
            for (const std::pair<qlonglong, qint64>& at : readyAt) {
                if (at.first == takeId) {
                    return at.second;
                }
            }

            return -1;
        };

        clock.start();
        renderer.request(m.image.imageId, m.image.mainTake);
        ASSERT_TRUE(waitUntil([&]() { return answers.has(m.image.mainTake) || !answers.failure.isEmpty(); }, timeoutMs)) << label << " cold";
        ASSERT_TRUE(answers.failure.isEmpty()) << label << " cold: " << answers.failure.toStdString();
        report(label + ".cold.ms", timeOf(m.image.mainTake), "ms");
        const qint64 pid = renderer.workerPid();
        ASSERT_GT(pid, 0);
        report(label + ".cold.vmhwm", peakRssKb(pid), "kB");

        clock.restart();
        renderer.request(m.image.imageId, m.image.takeB);
        ASSERT_TRUE(waitUntil([&]() { return answers.has(m.image.takeB) || !answers.failure.isEmpty(); }, timeoutMs)) << label << " warm";
        ASSERT_TRUE(answers.failure.isEmpty()) << label << " warm: " << answers.failure.toStdString();
        report(label + ".warm.ms", timeOf(m.image.takeB), "ms");
        EXPECT_EQ(pid, renderer.workerPid()) << "the warm take rendered on the cold take's child";
        report(label + ".warm.vmhwm", peakRssKb(renderer.workerPid()), "kB");

        // A background render of a fresh take, and 0.5 s into it a visible request for another.
        const int jobsBefore = renderer.jobsSent();
        renderer.requestBackground(m.image.imageId, m.image.takeC);
        ASSERT_TRUE(waitUntil([&]() { return (renderer.backgroundActive() && renderer.jobsSent() > jobsBefore) || answers.has(m.image.takeC) || !answers.failure.isEmpty(); }, timeoutMs));
        ASSERT_TRUE(answers.failure.isEmpty()) << label << " background: " << answers.failure.toStdString();
        const bool backgroundFinishedEarly = answers.has(m.image.takeC);
        waitUntil([]() { return false; }, 500);
        const int startsBefore = renderer.workerStartCount();
        clock.restart();
        renderer.request(m.image.imageId, m.image.takeD);
        ASSERT_TRUE(waitUntil([&]() { return answers.has(m.image.takeD) || !answers.failure.isEmpty(); }, timeoutMs)) << label << " visible during background";
        ASSERT_TRUE(answers.failure.isEmpty()) << label << " visible during background: " << answers.failure.toStdString();
        report(label + ".visibleDuringBackground.ms", timeOf(m.image.takeD), "ms");
        report(label + ".visibleDuringBackground.childStarts", renderer.workerStartCount() - startsBefore, "starts");
        report(label + ".visibleDuringBackground.backgroundFinishedFirst", (backgroundFinishedEarly || answers.has(m.image.takeC)) ? 1 : 0, "bool");
        EXPECT_TRUE(waitUntil([&]() { return answers.has(m.image.takeC) || !answers.failure.isEmpty(); }, timeoutMs)) << label << " background";
        if (renderer.workerPid() > 0) {
            report(label + ".end.vmhwm", peakRssKb(renderer.workerPid()), "kB");
        }

        QObject::disconnect(&renderer, nullptr, nullptr, nullptr);
        renderer.setCatalog(nullptr);
    }
    catalog.reset();
}
