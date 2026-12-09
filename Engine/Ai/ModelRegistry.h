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

#ifndef Engine_Ai_ModelRegistry_h
#define Engine_Ai_ModelRegistry_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

NATRON_NAMESPACE_ENTER

enum class AiModelTask {
    eMaskObject,
    eDenoise,
    eDenoiseRawBayer,
    eDenoiseLinear,
    eUpscale2x,
    eUpscale4x,
    eOpticalFlow,
};

// The manifest's spelling: "mask-object", "denoise", "denoise-raw-bayer", ...
std::string_view aiModelTaskName(AiModelTask task);
std::optional<AiModelTask> aiModelTaskFromName(std::string_view name);

class ModelRegistryError
    : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

enum class AiModelFormat {
    // Run by OpenVINO on the CPU, and by ONNX Runtime.
    eOnnx,
    // .ncnn.param and .ncnn.bin pairs, run by ncnn.
    eNcnn,
};

// The manifest's spelling: "onnx", "ncnn".
std::string_view aiModelFormatName(AiModelFormat format);
std::optional<AiModelFormat> aiModelFormatFromName(std::string_view name);

/**
 * @brief One format of a model: the package (a darktable-ai .dtmodel) holding it and the files of
 * that package the model runs. Several models may share a package of one format, and so its
 * download and install folder.
 **/
struct AiModelPackageRef {
    std::string package;
    // Relative to the package folder: .onnx files, or each .ncnn.param followed by its .ncnn.bin,
    // then any data files (isModelDataFile()) the host reads beside them.
    std::vector<std::string> files;
    std::string url;
    // Lowercase hex digest of the package file.
    std::string sha256;
    std::uint64_t size = 0;
    // ncnn only: whether the backend may compute in half precision, and whether it may store the
    // weights as half. Off unless the manifest turns them on for a model that holds up.
    bool fp16 = false;
    bool fp16Storage = false;
};

/**
 * @brief One model of the manifest, with a package per format it comes in. Every model has an
 * ONNX package, so that it always runs on the CPU; an ncnn package is optional.
 **/
struct AiModelEntry {
    std::string id;
    AiModelTask task = AiModelTask::eDenoise;
    std::string name;
    std::map<AiModelFormat, AiModelPackageRef> packages;
    std::string weightsLicence;
    std::string trainingDataLicence;
    // darktable-ai's OSAID v1.0 classification: "Open Source AI", "Open Weights" or "Open Model".
    std::string osaid;
    std::string cardUrl;
    bool isDefault = false;

    // Null when the model does not come in that format.
    const AiModelPackageRef* package(AiModelFormat format) const;

    // What downloading the model fetches: every format's package.
    std::uint64_t downloadSize() const;
};

enum class AiModelStatus {
    eInstalled,
    eMissing,
    // The id is not in the manifest.
    eUnknown,
};

struct AiModelResolution {
    AiModelStatus status = AiModelStatus::eUnknown;
    // Set unless the id is unknown, installed or not.
    const AiModelEntry* entry = nullptr;
    AiModelFormat format = AiModelFormat::eOnnx;
    // The package of format, or null when the model does not come in it.
    const AiModelPackageRef* package = nullptr;
    // The package folder, which holds config.json and the model's files once installed.
    std::string directory;
    // What the model's code opens, as absolute paths in manifest order: each .onnx file, and the
    // .ncnn.param of each ncnn model, whose .ncnn.bin sits beside it. Data files are not listed.
    std::vector<std::string> files;
};

/**
 * @brief The ONNX file that runs instead of ncnnPath, a file of entry's ncnn package, when that
 * ncnn model cannot run on a GPU: the .onnx at the position ncnnPath has among the .ncnn.param
 * files of entry's ncnn package, in the ONNX package's folder beside the ncnn one. Empty when ncnnPath is no
 * such file or entry has no ONNX package.
 **/
std::string aiOnnxCounterpart(const AiModelEntry& entry,
                              const std::string& ncnnPath);

/**
 * @brief The models of a manifest and where they install: <modelsDirectory>/<package>/ for each
 * package of each format, holding the package's config.json and model files. Immutable once built, so it may be shared between
 * threads; resolve() looks at the disk each time it is called.
 **/
class ModelRegistry {
public:
    static constexpr int kSchemaVersion = 3;

    /**
     * @brief Parses manifest, a JSON document in the format of Engine/Ai/data/ai_models.json.
     * Throws ModelRegistryError naming the first problem: another schema version, an unknown
     * task or format, a missing field, a model without an onnx package, a model file list that is
     * not valid for its format (see modelFilesProblem()), a duplicate id, a package whose entries
     * disagree on its download, a package name used by two formats, or more than one default for a
     * task.
     **/
    ModelRegistry(const std::string& manifest, const std::string& modelsDirectory);

    /**
     * @brief The manifest compiled into Natron, a Qt resource.
     **/
    static std::string builtinManifest();

    // Names a manifest file that replaces the built-in one, for tests that must not use the network.
    static constexpr const char* kManifestEnvVar = "NATRON_AI_MANIFEST";

    /**
     * @brief The manifest process() uses: the file NATRON_AI_MANIFEST names, else the built-in one.
     * Throws ModelRegistryError when that file cannot be read.
     **/
    static std::string processManifest();

    /**
     * @brief <user data dir>/models.
     **/
    static std::string defaultModelsDirectory();

    /**
     * @brief processManifest() over the default models directory, built on first use.
     **/
    static std::shared_ptr<const ModelRegistry> process();

    const std::vector<AiModelEntry>& models() const
    {
        return _models;
    }

    const std::string& modelsDirectory() const
    {
        return _modelsDirectory;
    }

    // The darktable-ai release tag the manifest pins, empty when it names none.
    const std::string& sourceTag() const
    {
        return _sourceTag;
    }

    const AiModelEntry* find(std::string_view id) const;

    // The ids of the models for a task, in manifest order.
    std::vector<std::string> byTask(AiModelTask task) const;

    // The task's default model, or the first of its models when none is marked, or null.
    const AiModelEntry* defaultFor(AiModelTask task) const;

    // Every model whose package of format is entry's, entry included, in manifest order. Empty when
    // entry does not come in format.
    std::vector<const AiModelEntry*> packageModels(const AiModelEntry& entry, AiModelFormat format) const;

    // Every model sharing any package of entry's, entry included, in manifest order.
    std::vector<const AiModelEntry*> packageModels(const AiModelEntry& entry) const;

    std::string packageDirectory(const AiModelPackageRef& package) const;

    /**
     * @brief The model in one format: installed when that format's package folder holds
     * config.json, every file of the model, both halves of an ncnn pair included, and an install
     * record (readInstallRecord()) naming the manifest's sha256 for the package, so a folder left
     * by another release of the package, or laid out by hand without a record, is missing. Missing, with
     * a null package and no files, when the model does not come in format.
     **/
    AiModelResolution resolve(std::string_view id, AiModelFormat format) const;

    /**
     * @brief The model in the format InferenceSession::formatFor() picks for Preferences, installed
     * only when every format of the model is: a partly installed model is missing, so that
     * downloading it fetches the rest.
     **/
    AiModelResolution resolve(std::string_view id) const;

    /**
     * @brief Installed when every format of the model is, as resolve() reports it, without picking
     * a format: picking one may probe the Vulkan devices, which status displays have no need of.
     **/
    AiModelStatus status(std::string_view id) const;

private:
    std::vector<AiModelEntry> _models;
    std::string _modelsDirectory;
    std::string _sourceTag;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Ai_ModelRegistry_h
