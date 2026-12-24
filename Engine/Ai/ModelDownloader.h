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

#ifndef Engine_Ai_ModelDownloader_h
#define Engine_Ai_ModelDownloader_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <memory>
#include <string>
#include <utility>

#include <QObject>
#include <QString>

#include "Engine/Ai/ModelRegistry.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Downloads and installs the manifest's models. Downloading a model fetches the package of
 * each of its formats. A package streams into <models>/.tmp-<package>/, has its size and sha256
 * checked against the manifest, is unpacked, has every model of the package checked against its
 * config.json, gets the install record (writeInstallRecord()) holding its sha256, and only then
 * takes the place of <models>/<package>/. Any failure deletes the temporary folder and leaves the
 * installed packages as they were. A failed or cancelled download
 * starts over from the beginning.
 *
 * Models sharing a package share its download: asking for a model whose package is already
 * downloading joins that download. The signals are emitted for every model of a package being
 * downloaded, and a model finishes once none of its packages is downloading any more.
 *
 * Lives on a thread with an event loop. Unpacking runs on the global thread pool.
 **/
class ModelDownloader
    : public QObject {
    Q_OBJECT

public:
    explicit ModelDownloader(std::shared_ptr<const ModelRegistry> registry, QObject* parent = nullptr);
    ~ModelDownloader() override;

    /**
     * @brief The downloader over ModelRegistry::process(), owned by the application. Created by
     * the first call, which must come from the main thread.
     **/
    static ModelDownloader* process();

    const std::shared_ptr<const ModelRegistry>& registry() const
    {
        return _registry;
    }

    /**
     * @brief Why this process cannot make HTTPS requests, or empty when Qt has a TLS backend
     * that implements sockets. Names the backends Qt found and where it looked for them.
     **/
    static std::string tlsUnavailableReason();

    /**
     * @brief Starts downloading the packages of model id that are not installed, joining those
     * already downloading; when every package is installed and none is downloading, downloads
     * them all again. Returns false, setting error and emitting nothing, when the id is unknown, a
     * package is served over HTTPS and tlsUnavailableReason() is not empty, or a temporary folder
     * cannot be made; otherwise started() is emitted and finished() follows.
     **/
    bool start(const std::string& id, std::string* error = nullptr);

    /**
     * @brief Cancels the download of each of id's packages, for every model joined to it. Once
     * unpacking has begun the install still stops before anything is renamed into place.
     **/
    void cancel(const std::string& id);

    bool isDownloading(const std::string& id) const;

    /**
     * @brief Deletes the installed package of each format of model id, and so every model sharing
     * one of them, and drops the cached inference sessions so none keeps a deleted model open.
     * Refused, setting error, while one of the packages is downloading or when a folder cannot be
     * deleted. Emits removed() for every model sharing a package of id.
     **/
    bool remove(const std::string& id, std::string* error = nullptr);

    /**
     * @brief start(), then waits for the result on a local event loop. For the command line
     * and tests.
     **/
    bool download(const std::string& id, std::string* error = nullptr);

Q_SIGNALS:
    // From start(), for id and every model joined to the packages it starts.
    void started(const QString& id);
    // Over every package of id being downloaded; total is their size in the manifest.
    void progress(const QString& id, qint64 received, qint64 total);
    void finished(const QString& id, bool ok, const QString& error);
    void removed(const QString& id);

private:
    struct Job;

    // A model with a package downloading: received and total bytes per package, and the first error.
    struct ModelProgress {
        std::map<std::string, std::pair<qint64, qint64>> packages;
        std::string error;
    };

    Job* findJob(const std::string& package) const;
    bool downloadingAny(const AiModelEntry& entry) const;
    std::unique_ptr<Job> prepareJob(const std::string& requestedId, const AiModelEntry& entry, AiModelFormat format, std::string* error);
    void launchJob(std::unique_ptr<Job> job);
    void onDataReady(const std::string& package);
    void onProgress(const std::string& package, qint64 received);
    void onDownloaded(const std::string& package);
    void finishJob(const std::string& package, const std::string& error);

    std::shared_ptr<const ModelRegistry> _registry;
    std::map<std::string, std::unique_ptr<Job>> _jobs;
    std::map<std::string, ModelProgress> _active;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Ai_ModelDownloader_h
