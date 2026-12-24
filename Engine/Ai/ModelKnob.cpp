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

#include "ModelKnob.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <utility>

#include <QObject>
#include <QString>

#include "Engine/Ai/InferenceSession.h"
#include "Engine/Ai/ModelDownloader.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Settings.h"
#include "Serialization/SerializationFwd.h"

NATRON_NAMESPACE_ENTER

namespace {

std::string
htmlEscaped(const std::string& text)
{
    return QString::fromStdString(text).toHtmlEscaped().toStdString();
}

bool
researchOnlyTrainingData(const AiModelEntry& entry)
{
    const QString licence = QString::fromStdString(entry.trainingDataLicence);

    return licence.contains(QLatin1String("research-only"), Qt::CaseInsensitive) || licence.contains(QLatin1String("research only"), Qt::CaseInsensitive);
}

} // namespace

ModelKnob::ModelKnob(EffectInstance* effect,
                     const std::vector<AiModelTask>& tasks,
                     ModelDownloader* downloader)
    : _effect(effect)
    , _tasks(tasks)
    , _downloader(downloader)
    , _context(new QObject)
{
}

void
ModelKnob::connectDownloader()
{
    // Lambdas on a context object the helper owns keep this class free of moc, and disconnect
    // themselves when the helper goes.
    QObject::connect(_downloader, &ModelDownloader::finished, _context.get(),
                     [this](const QString& id, bool ok, const QString& error) {
                         const std::string modelIdString = id.toStdString();
                         const std::string failure = "Downloading the model " + modelIdString + " failed: " + error.toStdString();
                         {
                             QMutexLocker locker(&_mutex);
                             _failedModelId = ok ? std::string() : modelIdString;
                             _downloadFailure = ok ? std::string() : failure;
                         }
                         onModelsChanged(modelIdString);
                         if (!ok && (modelIdString == modelId())) {
                             postError(failure);
                         }
                     });
    QObject::connect(_downloader, &ModelDownloader::started, _context.get(),
                     [this](const QString& id) {
                         if (id.toStdString() == modelId()) {
                             updateDownloadKnob();
                         }
                     });
    QObject::connect(_downloader, &ModelDownloader::removed, _context.get(),
                     [this](const QString& id) {
                         onModelsChanged(id.toStdString());
                     });
}

ModelKnob::~ModelKnob() = default;

std::unique_ptr<ModelKnob>
ModelKnob::create(EffectInstance* effect,
                  const KnobPagePtr& page,
                  AiModelTask task,
                  ModelDownloader* downloader)
{
    return create(effect, page, std::vector<AiModelTask> { task }, downloader);
}

std::unique_ptr<ModelKnob>
ModelKnob::create(EffectInstance* effect,
                  const KnobPagePtr& page,
                  const std::vector<AiModelTask>& tasks,
                  ModelDownloader* downloader)
{
    return make(effect, page, tasks, downloader, false);
}

std::unique_ptr<ModelKnob>
ModelKnob::createDeferred(EffectInstance* effect,
                          const KnobPagePtr& page,
                          AiModelTask task)
{
    return make(effect, page, std::vector<AiModelTask> { task }, nullptr, true);
}

std::unique_ptr<ModelKnob>
ModelKnob::make(EffectInstance* effect,
                const KnobPagePtr& page,
                const std::vector<AiModelTask>& tasks,
                ModelDownloader* downloader,
                bool deferred)
{
    if (tasks.empty()) {
        throw std::invalid_argument("ModelKnob::create: no task");
    }
    if (!downloader) {
        downloader = ModelDownloader::process();
    }
    std::unique_ptr<ModelKnob> helper(new ModelKnob(effect, tasks, downloader));

    KnobChoicePtr model = AppManager::createKnob<KnobChoice>(effect, std::string("Model"));
    model->setName("model");
    model->setAnimationEnabled(false);
    model->setHintToolTip(std::string("The model this node runs. A model that is not installed can be downloaded "
                                      "with Download Model, or in Preferences > AI Models."));
    page->addKnob(model);
    helper->_model = model;
    if (deferred) {
        helper->listEntriesByName();
    } else {
        helper->activate();
    }
    if (const AiModelEntry* knobDefault = registryDefault(*downloader->registry(), tasks)) {
        model->setDefaultValueFromID(knobDefault->id);
    }

    KnobButtonPtr download = AppManager::createKnob<KnobButton>(effect, std::string("Download Model"));
    download->setName("downloadModel");
    download->setEvaluateOnChange(false);
    download->setHintToolTip(std::string("Downloads the selected model, after showing its licences."));
    page->addKnob(download);
    helper->_download = download;
    helper->updateDownloadKnob();

    return helper;
}

const AiModelEntry*
ModelKnob::defaultModel(const ModelRegistry& registry,
                        AiModelTask task)
{
    return defaultModel(registry, std::vector<AiModelTask> { task });
}

const AiModelEntry*
ModelKnob::registryDefault(const ModelRegistry& registry,
                           const std::vector<AiModelTask>& tasks)
{
    for (AiModelTask task : tasks) {
        if (const AiModelEntry* entry = registry.defaultFor(task)) {
            return entry;
        }
    }

    return nullptr;
}

const AiModelEntry*
ModelKnob::defaultModel(const ModelRegistry& registry,
                        const std::vector<AiModelTask>& tasks)
{
    const SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();

    if (settings) {
        for (AiModelTask task : tasks) {
            const AiModelEntry* picked = registry.find(settings->getAiDefaultModel(task));
            if (picked && (picked->task == task)) {
                return picked;
            }
        }
    }

    return registryDefault(registry, tasks);
}

std::string
ModelKnob::licenceNotice(const AiModelEntry& entry)
{
    std::string html = "<p>" + htmlEscaped(entry.name) + " (" + htmlEscaped(entry.id) + ") is published under these licences:</p>"
                                                                                        "<table>"
                                                                                        "<tr><td>Weights:</td><td>"
        + htmlEscaped(entry.weightsLicence) + "</td></tr>"
                                              "<tr><td>Training data:</td><td>"
        + htmlEscaped(entry.trainingDataLicence) + "</td></tr>"
                                                   "<tr><td>OSAID class:</td><td>"
        + htmlEscaped(entry.osaid) + "</td></tr>"
                                     "</table>";
    if (researchOnlyTrainingData(entry)) {
        html += "<p><b>Part of its training data is licensed for research use only.</b> Check that this "
                "licence allows your use of the model before you download it.</p>";
    }
    if (!entry.cardUrl.empty()) {
        html += "<p>Model card: <a href=\"" + htmlEscaped(entry.cardUrl) + "\">" + htmlEscaped(entry.cardUrl) + "</a></p>";
    }
    html += "<p>Download it?</p>";

    return html;
}

KnobChoicePtr
ModelKnob::modelKnob() const
{
    return _model.lock();
}

KnobButtonPtr
ModelKnob::downloadKnob() const
{
    return _download.lock();
}

std::string
ModelKnob::modelId() const
{
    KnobChoicePtr model = _model.lock();

    return model ? model->getActiveEntry().id : std::string();
}

void
ModelKnob::onEffectCreated(const CreateNodeArgs& args)
{
    if (args.getProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization)) {
        return;
    }
    KnobChoicePtr model = _model.lock();
    const AiModelEntry* picked = defaultModel(*_downloader->registry(), _tasks);
    if (model && picked && (picked->id != modelId())) {
        model->setValueFromID(picked->id, 0);
    }
    updateDownloadKnob();
}

std::optional<ModelKnob::Resolved>
ModelKnob::resolve()
{
    std::string error;
    std::optional<Resolved> resolved = resolve(&error);

    if (resolved) {
        clearOwnError();
    } else {
        postError(error);
    }

    return resolved;
}

std::optional<ModelKnob::Resolved>
ModelKnob::resolve(std::string* error)
{
    const SettingsPtr settings = appPTR->getCurrentSettings();

    if (!settings || !settings->isAiEnabled()) {
        *error = "AI is disabled. Enable it in Preferences > AI.";

        return std::nullopt;
    }

    const std::string id = modelId();
    std::optional<Resolved> cached;
    {
        QMutexLocker locker(&_mutex);
        cached = _resolved;
    }
    // The format follows the AI Device and the GPU Natron computes on, which change without the
    // model changing.
    if (cached && (cached->entry->id == id) && (cached->format == InferenceSession::formatFor(*cached->entry))) {
        return cached;
    }
    if (id.empty()) {
        *error = "No model is selected.";

        return std::nullopt;
    }
    const AiModelResolution resolution = _downloader->registry()->resolve(id);
    switch (resolution.status) {
    case AiModelStatus::eUnknown:
        *error = "unknown model `" + id + "`: this version of Natron does not list it.";

        return std::nullopt;
    case AiModelStatus::eMissing: {
        std::string failure;
        {
            QMutexLocker locker(&_mutex);
            if (_failedModelId == id) {
                failure = _downloadFailure;
            }
        }
        if (!failure.empty()) {
            *error = failure;

            return std::nullopt;
        }
        *error = "The model " + resolution.entry->name + " (" + id + ") is not installed. Press Download Model, "
                                                                     "or download it in Preferences > AI Models.";

        return std::nullopt;
    }
    case AiModelStatus::eInstalled:
        break;
    }
    Resolved fresh;
    fresh.entry = resolution.entry;
    fresh.format = resolution.format;
    fresh.package = resolution.package;
    fresh.directory = resolution.directory;
    fresh.files = resolution.files;
    try {
        fresh.config = readModelConfig(resolution.directory, resolution.package->files.front());
    } catch (const std::exception& e) {
        *error = "The model " + id + " is installed but its config.json cannot be read: " + e.what();

        return std::nullopt;
    }
    QMutexLocker locker(&_mutex);
    _resolved = fresh;

    return fresh;
}

void
ModelKnob::appendHash(ContentHasher& h)
{
    const SettingsPtr settings = appPTR->getCurrentSettings();
    const AiModelEntry* entry = (settings && settings->isAiEnabled()) ? _downloader->registry()->find(modelId()) : nullptr;
    // Hashes are read on the main thread, which must not wait for ncnn's Vulkan instance to pick
    // the format. Until it is listed the hash stands for the model under these options, and every
    // hash is invalidated once the format is known.
    if (entry && !InferenceSession::formatForWithoutWaiting(*entry)) {
        const AiSessionOptions options = InferenceSession::formatChoiceOptions();
        h.appendString("pending");
        h.appendString(entry->id);
        h.appendI64((std::int64_t)options.device);
        h.appendI64((std::int64_t)options.gpuIndex);
        h.appendString(options.gpuUuid);

        return;
    }
    std::string ignored;
    const std::optional<Resolved> resolved = resolve(&ignored);
    if (!resolved || resolved->files.empty()) {
        h.appendString(std::string());

        return;
    }
    // The resolution is cached per model id, so the file itself is what shows a reinstall.
    const std::string& path = resolved->files.front();
    std::error_code sizeError;
    std::error_code timeError;
    const std::uintmax_t size = std::filesystem::file_size(path, sizeError);
    const auto mtime = std::filesystem::last_write_time(path, timeError);
    h.appendString(std::string(aiModelFormatName(resolved->format)));
    h.appendString(path);
    h.appendString(resolved->package->sha256);
    h.appendU64(sizeError ? 0 : (U64)size);
    h.appendI64(timeError ? 0 : (std::int64_t)mtime.time_since_epoch().count());
}

bool
ModelKnob::knobChanged(KnobI* k)
{
    KnobButtonPtr download = _download.lock();
    KnobChoicePtr model = _model.lock();

    if (model && (k == model.get())) {
        updateDownloadKnob();

        return true;
    }
    if (!download || (k != download.get())) {
        return false;
    }

    const std::string id = modelId();
    const AiModelStatus status = _downloader->registry()->status(id);
    const AiModelEntry* entry = _downloader->registry()->find(id);
    if ((status == AiModelStatus::eUnknown) || !entry) {
        postError("unknown model `" + id + "`: this version of Natron does not list it.");

        return true;
    }
    if ((status == AiModelStatus::eInstalled) || _downloader->isDownloading(id)) {
        return true;
    }
    const AppInstancePtr app = _effect->getApp();
    if (app && (app->questionDialog("Download Model", licenceNotice(*entry), true, StandardButtons(eStandardButtonYes | eStandardButtonNo), eStandardButtonNo) != eStandardButtonYes)) {
        return true;
    }
    {
        QMutexLocker locker(&_mutex);
        _failedModelId.clear();
        _downloadFailure.clear();
    }
    std::string error;
    if (!_downloader->start(id, &error)) {
        postError("Downloading the model " + id + " failed: " + error);
    }

    return true;
}

void
ModelKnob::activate()
{
    if (_activated) {
        return;
    }
    _activated = true;
    connectDownloader();
    refreshEntries();
}

void
ModelKnob::listEntriesByName()
{
    KnobChoicePtr model = _model.lock();

    if (!model) {
        return;
    }
    const ModelRegistry& registry = *_downloader->registry();
    std::vector<ChoiceOption> options;
    for (AiModelTask task : _tasks) {
        for (const std::string& id : registry.byTask(task)) {
            if (const AiModelEntry* entry = registry.find(id)) {
                options.emplace_back(id, entry->name, entry->id);
            }
        }
    }
    model->populateChoices(options);
}

void
ModelKnob::refreshEntries()
{
    KnobChoicePtr model = _model.lock();

    if (!model) {
        return;
    }
    const ModelRegistry& registry = *_downloader->registry();
    std::vector<ChoiceOption> options;
    for (AiModelTask task : _tasks) {
        for (const std::string& id : registry.byTask(task)) {
            const AiModelEntry* entry = registry.find(id);
            if (!entry) {
                continue;
            }
            const bool installed = (registry.status(id) == AiModelStatus::eInstalled);
            options.emplace_back(id,
                                 entry->name + (installed ? std::string() : std::string(" (not installed)")),
                                 entry->id);
        }
    }
    model->populateChoices(options);
    updateDownloadKnob();
}

void
ModelKnob::updateDownloadKnob()
{
    KnobButtonPtr download = _download.lock();

    if (!download || !_activated) {
        return;
    }
    const std::string id = modelId();
    const bool installed = (_downloader->registry()->status(id) == AiModelStatus::eInstalled);
    download->setAllDimensionsEnabled(!installed && !_downloader->isDownloading(id));
}

void
ModelKnob::onModelsChanged(const std::string& id)
{
    const AiModelEntry* entry = _downloader->registry()->find(id);

    if (!entry || !listsTask(entry->task)) {
        return;
    }
    {
        QMutexLocker locker(&_mutex);
        _resolved.reset();
    }
    refreshEntries();
    if (_feedsRender) {
        _effect->incrHashAndEvaluate(true, false);
    }
}

void
ModelKnob::setFeedsRender(bool feeds)
{
    _feedsRender = feeds;
    if (KnobChoicePtr model = _model.lock()) {
        model->setEvaluateOnChange(feeds);
        model->setHashExempt(!feeds);
    }
    if (KnobButtonPtr download = _download.lock()) {
        download->setHashExempt(!feeds);
    }
}

bool
ModelKnob::listsTask(AiModelTask task) const
{
    return std::find(_tasks.begin(), _tasks.end(), task) != _tasks.end();
}

void
ModelKnob::postError(const std::string& message)
{
    const NodePtr node = _effect->getNode();

    if (!node) {
        return;
    }
    {
        QMutexLocker locker(&_mutex);
        _postedError = message;
    }
    // Renders call this every time; posting the same message again would only repaint the node.
    QString current;
    int type = 0;
    node->getPersistentMessage(&current, &type, false);
    if ((type == eMessageTypeError) && (current == QString::fromStdString(message))) {
        return;
    }
    node->setPersistentMessage(eMessageTypeError, message);
}

void
ModelKnob::clearOwnError()
{
    std::string posted;
    {
        QMutexLocker locker(&_mutex);
        posted.swap(_postedError);
    }
    if (posted.empty()) {
        return;
    }
    const NodePtr node = _effect->getNode();
    if (!node) {
        return;
    }
    QString current;
    int type = 0;
    node->getPersistentMessage(&current, &type, false);
    if (current == QString::fromStdString(posted)) {
        node->clearPersistentMessage(false);
    }
}

NATRON_NAMESPACE_EXIT
