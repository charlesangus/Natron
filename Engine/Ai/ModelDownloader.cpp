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

#include "ModelDownloader.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QFutureWatcher>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSslError>
#include <QSslSocket>
#include <QStringList>
#include <QUrl>
#include <QtConcurrentRun>

#include "Engine/Ai/InferenceSession.h"
#include "Engine/Ai/ModelPackage.h"
#include "Engine/FileDownloader.h"

NATRON_NAMESPACE_ENTER

namespace {

// What the install step needs, copied so the worker shares nothing with the downloader.
struct InstallRequest {
    std::string requestedId;
    std::string package;
    std::string sha256;
    std::uint64_t size = 0;
    // Each model of the package with its files.
    std::vector<std::pair<std::string, std::vector<std::string>>> models;
    std::filesystem::path modelsDirectory;
    std::filesystem::path temporary;
    std::filesystem::path archive;
    std::shared_ptr<std::atomic<bool>> cancelled;
};

const char* const kCancelled = "download cancelled";
// Model archives come from CDNs that can pause for longer than the 5 s default between chunks.
const int kModelHeartbeatMs = 30000;

std::string
joined(const QStringList& list)
{
    return list.isEmpty() ? std::string("none") : list.join(QStringLiteral(", ")).toStdString();
}

// Separates the TLS backend, certificate and HTTP failures that QNetworkReply::errorString()
// reports in the same few words.
std::string
describeNetworkError(QNetworkReply::NetworkError error,
                     const QString& errorString,
                     int httpStatus,
                     const QString& httpReason,
                     const QStringList& sslErrors,
                     const QUrl& url)
{
    const std::string where = url.toDisplayString().toStdString();
    if (!sslErrors.isEmpty()) {
        return "the TLS certificate of " + url.host().toStdString() + " was refused (" + joined(sslErrors) + "); check the system clock and that the system CA certificates are installed";
    }
    if (error == QNetworkReply::SslHandshakeFailedError) {
        const std::string backend = ModelDownloader::tlsUnavailableReason();

        return backend.empty() ? "TLS handshake with " + url.host().toStdString() + " failed: " + errorString.toStdString() : backend;
    }
    if (httpStatus >= 400) {
        std::string message = "the server answered HTTP " + std::to_string(httpStatus);
        if (!httpReason.isEmpty()) {
            message += " " + httpReason.toStdString();
        }

        return message + " for " + where;
    }

    return errorString.toStdString() + " (" + where + ")";
}

// Empty on success.
std::string
installPackage(const InstallRequest& request)
{
    try {
        std::error_code ec;
        const std::uintmax_t size = std::filesystem::file_size(request.archive, ec);
        if (ec || (size != request.size)) {
            return "model \"" + request.requestedId + "\": downloaded " + (ec ? std::string("nothing") : std::to_string(size) + " bytes") + ", the manifest expects " + std::to_string(request.size);
        }
        const std::string sha256 = sha256OfFile(request.archive.string());
        if (sha256 != request.sha256) {
            return "model \"" + request.requestedId + "\": sha256 mismatch, expected " + request.sha256 + ", got " + sha256;
        }
        if (*request.cancelled) {
            return "model \"" + request.requestedId + "\": " + kCancelled;
        }

        const std::filesystem::path unpacked = request.temporary / request.package;
        unpackModelPackage(request.archive.string(), request.package, unpacked.string());
        for (const auto& model : request.models) {
            for (const std::string& file : model.second) {
                if (!std::filesystem::is_regular_file(unpacked / file, ec)) {
                    return "model \"" + model.first + "\": the package has no " + file;
                }
            }
            readModelConfig(unpacked.string(), model.second.front());
        }
        writeInstallRecord(unpacked.string(), sha256);
        if (*request.cancelled) {
            return "model \"" + request.requestedId + "\": " + kCancelled;
        }

        const std::filesystem::path installed = request.modelsDirectory / request.package;
        const std::filesystem::path previous = request.temporary / ".previous";
        const bool replacing = std::filesystem::exists(installed, ec);
        if (replacing) {
            std::filesystem::rename(installed, previous);
        }
        std::filesystem::rename(unpacked, installed, ec);
        if (ec) {
            if (replacing) {
                std::error_code restoreError;
                std::filesystem::rename(previous, installed, restoreError);
            }

            return "model \"" + request.requestedId + "\": cannot install into " + installed.string() + ": " + ec.message();
        }
    } catch (const std::exception& e) {
        return "model \"" + request.requestedId + "\": " + e.what();
    }

    return std::string();
}

} // anon namespace

struct ModelDownloader::Job {
    std::string requestedId;
    // The models sharing this package.
    std::vector<std::string> ids;
    std::string url;
    InstallRequest install;
    FileDownloader* downloader = nullptr;
    std::unique_ptr<QFile> file;
    std::string writeError;
    QStringList sslErrors;
};

ModelDownloader::ModelDownloader(std::shared_ptr<const ModelRegistry> registry,
                                 QObject* parent)
    : QObject(parent)
    , _registry(std::move(registry))
{
}

ModelDownloader::~ModelDownloader()
{
    for (auto& job : _jobs) {
        *job.second->install.cancelled = true;
        if (job.second->downloader) {
            QObject::disconnect(job.second->downloader, nullptr, this, nullptr);
            if (QNetworkReply* reply = job.second->downloader->getReply()) {
                QObject::disconnect(reply, nullptr, this, nullptr);
            }
            delete job.second->downloader;
        }
    }
}

std::string
ModelDownloader::tlsUnavailableReason()
{
    if (QSslSocket::supportsSsl() && QSslSocket::implementedClasses().contains(QSsl::ImplementedClass::Socket)) {
        return {};
    }
    const QStringList backends = QSslSocket::availableBackends();
    std::string reason = "HTTPS is unavailable because Qt could not initialise TLS: ";
    if (backends.isEmpty()) {
        QStringList folders;
        for (const QString& path : QCoreApplication::libraryPaths()) {
            folders.append(path + QStringLiteral("/tls"));
        }
        reason += "no TLS backend plug-in was found (looked in " + joined(folders) + ")";
    } else {
        reason += "the TLS backends found (" + joined(backends) + ") cannot open sockets";
        const QString built = QSslSocket::sslLibraryBuildVersionString();
        if (!built.isEmpty()) {
            reason += "; Qt was built against " + built.toStdString();
        }
    }

    return reason + ". Natron's TLS backend needs OpenSSL 3 (libssl.so.3 and libcrypto.so.3): reinstall Natron, or install OpenSSL 3 from your distribution.";
}

ModelDownloader*
ModelDownloader::process()
{
    static ModelDownloader* downloader = new ModelDownloader(ModelRegistry::process(), QCoreApplication::instance());

    return downloader;
}

ModelDownloader::Job*
ModelDownloader::findJob(const std::string& package) const
{
    const auto it = _jobs.find(package);

    return (it == _jobs.end()) ? nullptr : it->second.get();
}

bool
ModelDownloader::downloadingAny(const AiModelEntry& entry) const
{
    return std::any_of(entry.packages.begin(), entry.packages.end(), [this](const auto& ref) { return findJob(ref.second.package) != nullptr; });
}

std::unique_ptr<ModelDownloader::Job>
ModelDownloader::prepareJob(const std::string& requestedId,
                            const AiModelEntry& entry,
                            AiModelFormat format,
                            std::string* error)
{
    const AiModelPackageRef& ref = *entry.package(format);
    auto job = std::make_unique<Job>();
    job->requestedId = requestedId;
    job->url = ref.url;
    InstallRequest& install = job->install;
    install.requestedId = requestedId;
    install.package = ref.package;
    install.sha256 = ref.sha256;
    install.size = ref.size;
    for (const AiModelEntry* model : _registry->packageModels(entry, format)) {
        job->ids.push_back(model->id);
        install.models.emplace_back(model->id, model->package(format)->files);
    }
    install.modelsDirectory = _registry->modelsDirectory();
    install.temporary = install.modelsDirectory / (".tmp-" + ref.package);
    install.archive = install.temporary / (ref.package + ".dtmodel");
    install.cancelled = std::make_shared<std::atomic<bool>>(false);

    std::error_code ec;
    std::filesystem::remove_all(install.temporary, ec);
    std::filesystem::create_directories(install.temporary, ec);
    job->file = std::make_unique<QFile>(QString::fromStdString(install.archive.string()));
    if (ec || !job->file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error) {
            *error = "model \"" + requestedId + "\": cannot write " + install.archive.string() + ": " + (ec ? ec.message() : job->file->errorString().toStdString());
        }
        job->file.reset();
        std::filesystem::remove_all(install.temporary, ec);

        return nullptr;
    }

    return job;
}

void
ModelDownloader::launchJob(std::unique_ptr<Job> job)
{
    const std::string package = job->install.package;
    for (const std::string& id : job->ids) {
        _active[id].packages[package] = std::make_pair(qint64(0), (qint64)job->install.size);
    }
    job->downloader = new FileDownloader(QUrl(QString::fromStdString(job->url)), false, kModelHeartbeatMs);
    QNetworkReply* reply = job->downloader->getReply();
    QObject::connect(reply, &QNetworkReply::readyRead, this, [this, package] { onDataReady(package); });
    QObject::connect(reply, &QNetworkReply::sslErrors, this, [this, package](const QList<QSslError>& errors) {
        if (Job* sslJob = findJob(package)) {
            for (const QSslError& sslError : errors) {
                sslJob->sslErrors.append(sslError.errorString());
            }
        }
    });
    QObject::connect(reply, &QNetworkReply::downloadProgress, this, [this, package](qint64 received, qint64) { onProgress(package, received); });
    QObject::connect(job->downloader, &FileDownloader::downloaded, this, [this, package] { onDownloaded(package); });
    _jobs.emplace(package, std::move(job));
}

bool
ModelDownloader::start(const std::string& id,
                       std::string* error)
{
    const AiModelEntry* entry = _registry->find(id);
    if (!entry) {
        if (error) {
            *error = "unknown model \"" + id + "\"";
        }

        return false;
    }
    std::vector<AiModelFormat> wanted;
    for (const auto& ref : entry->packages) {
        if (!findJob(ref.second.package) && (_registry->resolve(id, ref.first).status != AiModelStatus::eInstalled)) {
            wanted.push_back(ref.first);
        }
    }
    if (wanted.empty() && !downloadingAny(*entry)) {
        for (const auto& ref : entry->packages) {
            wanted.push_back(ref.first);
        }
    }
    for (AiModelFormat format : wanted) {
        const QUrl url(QString::fromStdString(entry->package(format)->url));
        if (url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) == 0) {
            const std::string tls = tlsUnavailableReason();
            if (!tls.empty()) {
                if (error) {
                    *error = "model \"" + id + "\": cannot download: " + tls;
                }

                return false;
            }
        }
    }

    std::vector<std::unique_ptr<Job>> jobs;
    for (AiModelFormat format : wanted) {
        std::unique_ptr<Job> job = prepareJob(id, *entry, format, error);
        if (!job) {
            for (const std::unique_ptr<Job>& prepared : jobs) {
                prepared->file.reset();
                std::error_code ec;
                std::filesystem::remove_all(prepared->install.temporary, ec);
            }

            return false;
        }
        jobs.push_back(std::move(job));
    }
    std::set<std::string> joined { id };
    for (std::unique_ptr<Job>& job : jobs) {
        joined.insert(job->ids.begin(), job->ids.end());
        launchJob(std::move(job));
    }
    for (const std::string& model : joined) {
        Q_EMIT started(QString::fromStdString(model));
    }

    return true;
}

void
ModelDownloader::onDataReady(const std::string& package)
{
    Job* job = findJob(package);
    if (!job || !job->downloader || !job->file) {
        return;
    }
    QNetworkReply* reply = job->downloader->getReply();
    const QByteArray data = reply->readAll();
    if (job->writeError.empty() && (job->file->write(data) != data.size())) {
        job->writeError = "cannot write " + job->install.archive.string() + ": " + job->file->errorString().toStdString();
        reply->abort();
    }
}

void
ModelDownloader::onProgress(const std::string& package,
                            qint64 received)
{
    Job* job = findJob(package);
    if (!job) {
        return;
    }
    std::vector<std::pair<std::string, std::pair<qint64, qint64>>> updates;
    for (const std::string& id : job->ids) {
        const auto active = _active.find(id);
        if (active == _active.end()) {
            continue;
        }
        active->second.packages[package].first = received;
        qint64 sumReceived = 0;
        qint64 sumTotal = 0;
        for (const auto& bytes : active->second.packages) {
            sumReceived += bytes.second.first;
            sumTotal += bytes.second.second;
        }
        updates.emplace_back(id, std::make_pair(sumReceived, sumTotal));
    }
    for (const auto& update : updates) {
        Q_EMIT progress(QString::fromStdString(update.first), update.second.first, update.second.second);
    }
}

void
ModelDownloader::onDownloaded(const std::string& package)
{
    Job* job = findJob(package);
    if (!job || !job->downloader) {
        return;
    }
    QNetworkReply* reply = job->downloader->getReply();
    const QByteArray rest = job->downloader->downloadedData();
    if (job->writeError.empty() && !rest.isEmpty() && (job->file->write(rest) != rest.size())) {
        job->writeError = "cannot write " + job->install.archive.string() + ": " + job->file->errorString().toStdString();
    }
    job->file->close();
    job->file.reset();
    const QNetworkReply::NetworkError networkError = reply->error();
    const bool stalled = job->downloader->stalled();
    const std::string networkErrorString = (networkError == QNetworkReply::NoError) ? std::string() : stalled ? "the server stopped sending data for " + std::to_string(kModelHeartbeatMs / 1000) + " s (" + reply->url().toDisplayString().toStdString() + ")"
                                                                                                              : describeNetworkError(networkError, reply->errorString(), reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), reply->attribute(QNetworkRequest::HttpReasonPhraseAttribute).toString(), job->sslErrors, reply->url());
    job->downloader->deleteLater();
    job->downloader = nullptr;

    if (*job->install.cancelled) {
        finishJob(package, "model \"" + job->requestedId + "\": " + kCancelled);

        return;
    }
    if (!job->writeError.empty()) {
        finishJob(package, "model \"" + job->requestedId + "\": " + job->writeError);

        return;
    }
    if (networkError != QNetworkReply::NoError) {
        finishJob(package, "model \"" + job->requestedId + "\": download failed: " + networkErrorString);

        return;
    }

    auto* watcher = new QFutureWatcher<std::string>(this);
    QObject::connect(watcher, &QFutureWatcher<std::string>::finished, this, [this, watcher, package] {
        const std::string error = watcher->result();
        watcher->deleteLater();
        finishJob(package, error);
    });
    watcher->setFuture(QtConcurrent::run(installPackage, job->install));
}

void
ModelDownloader::finishJob(const std::string& package,
                           const std::string& error)
{
    const auto it = _jobs.find(package);
    if (it == _jobs.end()) {
        return;
    }
    std::unique_ptr<Job> job = std::move(it->second);
    _jobs.erase(it);

    std::error_code ec;
    std::filesystem::remove_all(job->install.temporary, ec);

    std::vector<std::pair<std::string, std::string>> done;
    for (const std::string& id : job->ids) {
        ModelProgress& model = _active[id];
        if (!error.empty() && model.error.empty()) {
            model.error = error;
        }
        const AiModelEntry* entry = _registry->find(id);
        if (!entry || !downloadingAny(*entry)) {
            done.emplace_back(id, model.error);
            _active.erase(id);
        }
    }
    for (const auto& model : done) {
        Q_EMIT finished(QString::fromStdString(model.first), model.second.empty(), QString::fromStdString(model.second));
    }
}

void
ModelDownloader::cancel(const std::string& id)
{
    const AiModelEntry* entry = _registry->find(id);
    if (!entry) {
        return;
    }
    std::vector<std::string> packages;
    for (const auto& ref : entry->packages) {
        packages.push_back(ref.second.package);
    }
    for (const std::string& package : packages) {
        // Looked up again each time: abort() may finish the reply, and so the job, before it returns.
        Job* job = findJob(package);
        if (!job) {
            continue;
        }
        *job->install.cancelled = true;
        if (job->downloader) {
            job->downloader->getReply()->abort();
        }
    }
}

bool
ModelDownloader::isDownloading(const std::string& id) const
{
    const AiModelEntry* entry = _registry->find(id);

    return entry && downloadingAny(*entry);
}

bool
ModelDownloader::remove(const std::string& id,
                        std::string* error)
{
    const AiModelEntry* entry = _registry->find(id);
    if (!entry) {
        if (error) {
            *error = "unknown model \"" + id + "\"";
        }

        return false;
    }
    if (downloadingAny(*entry)) {
        if (error) {
            *error = "model \"" + id + "\" is downloading";
        }

        return false;
    }

    std::string failure;
    for (const auto& ref : entry->packages) {
        const std::filesystem::path directory(_registry->packageDirectory(ref.second));
        std::error_code ec;
        std::filesystem::remove_all(directory, ec);
        if (ec && failure.empty()) {
            failure = "model \"" + id + "\": cannot delete " + directory.string() + ": " + ec.message();
        }
    }
    InferenceSession::clearCache();
    for (const AiModelEntry* model : _registry->packageModels(*entry)) {
        Q_EMIT removed(QString::fromStdString(model->id));
    }
    if (!failure.empty()) {
        if (error) {
            *error = failure;
        }

        return false;
    }

    return true;
}

bool
ModelDownloader::download(const std::string& id,
                          std::string* error)
{
    bool done = false;
    bool ok = false;
    QString message;
    QEventLoop loop;
    const QString qid = QString::fromStdString(id);
    const QMetaObject::Connection connection = QObject::connect(this, &ModelDownloader::finished, &loop,
                                                                [&](const QString& finishedId, bool finishedOk, const QString& finishedError) {
                                                                    if (finishedId == qid) {
                                                                        done = true;
                                                                        ok = finishedOk;
                                                                        message = finishedError;
                                                                        loop.quit();
                                                                    }
                                                                });
    if (!start(id, error)) {
        QObject::disconnect(connection);

        return false;
    }
    if (!done) {
        loop.exec();
    }
    QObject::disconnect(connection);
    if (!ok && error) {
        *error = message.toStdString();
    }

    return ok;
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_ModelDownloader.cpp"
