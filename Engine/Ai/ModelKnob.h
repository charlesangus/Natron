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

#ifndef Engine_Ai_ModelKnob_h
#define Engine_Ai_ModelKnob_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <QMutex>

#include "Engine/Ai/ModelPackage.h"
#include "Engine/Ai/ModelRegistry.h"
#include "Engine/EngineFwd.h"

class QObject;

NATRON_NAMESPACE_ENTER

class ContentHasher;
class ModelDownloader;

/**
 * @brief The model picker of an AI node: a "model" choice listing the models of one or more tasks
 * and a "downloadModel" button. The node owns it, forwards knobChanged() to it and calls resolve() when
 * it renders.
 **/
class ModelKnob {
public:
    struct Resolved {
        const AiModelEntry* entry = nullptr;
        // The format the model runs in, and its package.
        AiModelFormat format = AiModelFormat::eOnnx;
        const AiModelPackageRef* package = nullptr;
        // The package folder, which holds config.json.
        std::string directory;
        // What the model's code opens, as absolute paths in manifest order (see AiModelResolution).
        std::vector<std::string> files;
        ModelConfig config;
    };

    /**
     * @brief Adds the knobs to page. Call from initializeKnobs(). downloader defaults to
     * ModelDownloader::process(), and outlives the returned helper.
     **/
    static std::unique_ptr<ModelKnob> create(EffectInstance* effect,
                                             const KnobPagePtr& page,
                                             AiModelTask task,
                                             ModelDownloader* downloader = nullptr);

    /**
     * @brief As above, listing the models of every task in tasks, which must not be empty, task by
     * task in that order. The first task with a default in the registry gives the knob's default.
     **/
    static std::unique_ptr<ModelKnob> create(EffectInstance* effect,
                                             const KnobPagePtr& page,
                                             const std::vector<AiModelTask>& tasks,
                                             ModelDownloader* downloader = nullptr);

    /**
     * @brief As create(), for a tool that may never be used: the menu lists the task's models by
     * name only, and no model file is looked at and no download followed until activate().
     **/
    static std::unique_ptr<ModelKnob> createDeferred(EffectInstance* effect,
                                                     const KnobPagePtr& page,
                                                     AiModelTask task);

    ~ModelKnob();

    /**
     * @brief For a helper made by createDeferred(): marks the models that are not installed and
     * follows downloads and removals from now on. Does nothing after the first call. Main thread.
     **/
    void activate();

    /**
     * @brief The model the user made the default for task in Preferences, when the registry
     * lists it for that task, else the registry's default.
     **/
    static const AiModelEntry* defaultModel(const ModelRegistry& registry, AiModelTask task);

    /**
     * @brief The licence notice shown before a model is downloaded, as HTML: the weights and
     * training-data licences, the OSAID class and the model card link, with a warning when the
     * training data is licensed for research only.
     **/
    static std::string licenceNotice(const AiModelEntry& entry);

    KnobChoicePtr modelKnob() const;
    KnobButtonPtr downloadKnob() const;

    // The id the model knob holds, which may be one the manifest no longer lists.
    std::string modelId() const;

    /**
     * @brief The selected model, installed and with its config read. Otherwise sets the node's
     * persistent error (AI disabled, model not installed, unknown model or unreadable config) and
     * returns nothing; a later successful call takes that error back. Any thread.
     **/
    std::optional<Resolved> resolve();

    /**
     * @brief As resolve(), but hands the reason back in *error instead of posting it, and leaves
     * the node's messages alone: for tools whose node renders fine without the model.
     **/
    std::optional<Resolved> resolve(std::string* error);

    /**
     * @brief Appends what resolve(std::string*) picks to a node's content hash: the format, which
     * follows the AI Device and the GPU Natron computes on, and the file opened in it. Frames made by
     * another engine, or from a package since reinstalled, then live under another hash.
     **/
    void appendHash(ContentHasher& h);

    /**
     * @brief The model the knob defaults to for tasks: the registry default of the first task
     * that has one, or null.
     **/
    static const AiModelEntry* registryDefault(const ModelRegistry& registry, const std::vector<AiModelTask>& tasks);

    /**
     * @brief The model a node the user creates starts on: the Preferences default of the first
     * task in tasks the user chose one for, else registryDefault().
     **/
    static const AiModelEntry* defaultModel(const ModelRegistry& registry, const std::vector<AiModelTask>& tasks);

    const std::vector<AiModelTask>& tasks() const
    {
        return _tasks;
    }

    /**
     * @brief Selects the user's default model (see defaultModel()) on a node the user creates.
     * The knob's own default stays the registry's, so that a project saved without touching the
     * knob opens on the same model everywhere. Call from the node's onEffectCreated().
     **/
    void onEffectCreated(const CreateNodeArgs& args);

    /**
     * @brief Handles a press of the download button: starts downloading the selected model once
     * the user accepts its licences. Returns whether k was one of this helper's knobs.
     **/
    bool knobChanged(KnobI* k);

    /**
     * @brief For a tool whose node renders the same whatever model is picked: the knobs stay out
     * of the node's render hash, and neither picking a model nor installing or removing one
     * re-renders the node. Call once, right after create().
     **/
    void setFeedsRender(bool feeds);

private:
    ModelKnob(EffectInstance* effect, const std::vector<AiModelTask>& tasks, ModelDownloader* downloader);

    bool listsTask(AiModelTask task) const;

    static std::unique_ptr<ModelKnob> make(EffectInstance* effect, const KnobPagePtr& page,
                                           const std::vector<AiModelTask>& tasks, ModelDownloader* downloader,
                                           bool deferred);
    void connectDownloader();
    void listEntriesByName();
    void refreshEntries();
    // Download Model is enabled only while the selected model is neither installed nor downloading.
    void updateDownloadKnob();
    void onModelsChanged(const std::string& id);
    void postError(const std::string& message);
    void clearOwnError();

    EffectInstance* const _effect;
    const std::vector<AiModelTask> _tasks;
    ModelDownloader* const _downloader;
    std::unique_ptr<QObject> _context;
    KnobChoiceWPtr _model;
    KnobButtonWPtr _download;
    bool _feedsRender = true;
    bool _activated = false;

    mutable QMutex _mutex;
    std::optional<Resolved> _resolved;
    // The last error this helper posted, so it takes back only its own.
    std::string _postedError;
    // Why the last download of _failedModelId failed; the not-installed message would hide it while that model is missing.
    std::string _failedModelId;
    std::string _downloadFailure;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Ai_ModelKnob_h
