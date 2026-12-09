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
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1Char>
#include <QString>
#include <QTemporaryDir>

#include "Engine/Ai/ModelPackage.h"
#include "Engine/Ai/ModelRegistry.h"

NATRON_NAMESPACE_USING

namespace {

void
touch(const std::filesystem::path& path)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path) << "x";
}

// The record the downloader writes once it has unpacked a verified package; resolve() wants it.
void
recordInstall(const ModelRegistry& registry,
              const AiModelEntry& entry,
              AiModelFormat format)
{
    const AiModelPackageRef& package = *entry.package(format);
    writeInstallRecord(registry.packageDirectory(package), package.sha256);
}

QJsonObject
packageObject(const char* name,
              const QJsonArray& files,
              int size = 1)
{
    return QJsonObject {
        { QStringLiteral("package"), QString::fromLatin1(name) },
        { QStringLiteral("files"), files },
        { QStringLiteral("url"), QStringLiteral("file:///nowhere/") + QString::fromLatin1(name) + QStringLiteral(".dtmodel") },
        { QStringLiteral("sha256"), QString(64, QLatin1Char('0')) },
        { QStringLiteral("size"), size },
    };
}

QJsonObject
onnxPackage(const char* name = "pa")
{
    return packageObject(name, QJsonArray { QStringLiteral("model.onnx") });
}

QJsonObject
ncnnPackage(const char* name = "pa.ncnn")
{
    return packageObject(name, QJsonArray { QStringLiteral("model.ncnn.param"), QStringLiteral("model.ncnn.bin") });
}

QJsonObject
validEntry(const char* id = "a",
           const QJsonObject& packages = QJsonObject { { QStringLiteral("onnx"), onnxPackage() } })
{
    return QJsonObject {
        { QStringLiteral("id"), QString::fromLatin1(id) },
        { QStringLiteral("task"), QStringLiteral("denoise") },
        { QStringLiteral("name"), QStringLiteral("A") },
        { QStringLiteral("packages"), packages },
        { QStringLiteral("weightsLicence"), QStringLiteral("MIT") },
        { QStringLiteral("trainingDataLicence"), QStringLiteral("CC0") },
        { QStringLiteral("osaid"), QStringLiteral("Open Source AI") },
        { QStringLiteral("cardUrl"), QStringLiteral("https://example.invalid/card") },
    };
}

QJsonObject
bothFormats(const char* onnx = "pa",
            const char* ncnn = "pa.ncnn")
{
    return QJsonObject { { QStringLiteral("onnx"), onnxPackage(onnx) }, { QStringLiteral("ncnn"), ncnnPackage(ncnn) } };
}

std::string
manifest(const QJsonArray& models,
         int schema = 3)
{
    return QJsonDocument(QJsonObject { { QStringLiteral("schema"), schema }, { QStringLiteral("models"), models } }).toJson().toStdString();
}

std::string
manifestWith(const char* key,
             const QJsonValue& value)
{
    QJsonObject entry = validEntry();
    entry.insert(QString::fromLatin1(key), value);

    return manifest(QJsonArray { entry });
}

// The entry of validEntry() with key set in its package of format.
std::string
manifestWithPackage(const char* format,
                    const char* key,
                    const QJsonValue& value)
{
    QJsonObject packages = bothFormats();
    QJsonObject changed = packages.value(QString::fromLatin1(format)).toObject();
    changed.insert(QString::fromLatin1(key), value);
    packages.insert(QString::fromLatin1(format), changed);

    return manifest(QJsonArray { validEntry("a", packages) });
}

std::set<std::string>
idsOf(const std::vector<const AiModelEntry*>& entries)
{
    std::set<std::string> ids;
    for (const AiModelEntry* entry : entries) {
        ids.insert(entry->id);
    }

    return ids;
}

} // anon namespace

TEST(AiModelRegistry, BuiltinManifestParses)
{
    const ModelRegistry registry(ModelRegistry::builtinManifest(), "/nonexistent");

    EXPECT_EQ(registry.sourceTag(), "release-5.6.0");
    ASSERT_EQ(registry.models().size(), 13u);
    // Only the NIND models still run darktable-ai's own ONNX package; every other model's comes re-exported.
    const std::set<std::string> darktableOnnx { "denoise-nind", "rawdenoise-nind-bayer", "rawdenoise-nind-linear" };
    const std::string natron = "https://github.com/charlesangus/natron-models/releases/download/";
    for (const AiModelEntry& entry : registry.models()) {
        SCOPED_TRACE(entry.id);
        EXPECT_TRUE(entry.package(AiModelFormat::eOnnx) != nullptr);
        const bool fromDarktable = darktableOnnx.count(entry.id) == 1;
        for (const auto& ref : entry.packages) {
            const AiModelPackageRef& package = ref.second;
            SCOPED_TRACE(std::string(aiModelFormatName(ref.first)));
            const std::string origin = (ref.first == AiModelFormat::eNcnn) ? natron + (fromDarktable ? "ncnn-models-1/" : "ncnn-models-2/")
                : fromDarktable                                            ? "https://github.com/darktable-org/darktable-ai/releases/download/release-5.6.0/"
                                                                           : natron + "ncnn-models-2/";
            EXPECT_EQ(package.url, origin + package.package + ".dtmodel");
            EXPECT_FALSE(package.files.empty());
            EXPECT_TRUE(modelFilesProblem(package.files).empty());
            EXPECT_EQ(package.sha256.size(), 64u);
            EXPECT_GT(package.size, 0u);
        }
        EXPECT_FALSE(entry.weightsLicence.empty());
        EXPECT_FALSE(entry.trainingDataLicence.empty());
        EXPECT_FALSE(entry.osaid.empty());
    }
}

TEST(AiModelRegistry, PublishedModelsHaveNcnnPackagesAndAllHaveOnnx)
{
    const ModelRegistry registry(ModelRegistry::builtinManifest(), "/nonexistent");

    for (const AiModelEntry& entry : registry.models()) {
        SCOPED_TRACE(entry.id);
        const AiModelPackageRef* onnx = entry.package(AiModelFormat::eOnnx);
        ASSERT_TRUE(onnx != nullptr);
        std::vector<std::string> onnxGraphs, onnxData;
        for (const std::string& file : onnx->files) {
            EXPECT_TRUE(isOnnxModelFile(file) || isModelDataFile(file));
            (isOnnxModelFile(file) ? onnxGraphs : onnxData).push_back(file);
        }
        const AiModelPackageRef* ncnnRef = entry.package(AiModelFormat::eNcnn);
        EXPECT_EQ(entry.task != AiModelTask::eOpticalFlow, ncnnRef != nullptr);
        if (ncnnRef) {
            // Every ncnn graph has its ONNX counterpart at the same position, and both carry the same data files.
            EXPECT_TRUE(modelFilesProblem(ncnnRef->files).empty());
            std::vector<std::string> ncnnGraphs, ncnnData;
            for (const std::string& file : ncnnRef->files) {
                EXPECT_FALSE(isOnnxModelFile(file));
                if (isNcnnParamFile(file)) {
                    ncnnGraphs.push_back(file.substr(0, file.size() - std::string(".ncnn.param").size()) + ".onnx");
                } else if (isModelDataFile(file)) {
                    ncnnData.push_back(file);
                }
            }
            EXPECT_EQ(ncnnGraphs, onnxGraphs);
            EXPECT_EQ(ncnnData, onnxData);
        }
    }
    const AiModelEntry* nind = registry.find("denoise-nind");
    ASSERT_TRUE(nind != nullptr);
    EXPECT_FALSE(nind->package(AiModelFormat::eNcnn)->fp16);
    EXPECT_FALSE(nind->package(AiModelFormat::eNcnn)->fp16Storage);
    const AiModelEntry* realplksr = registry.find("upscale-realplksr-x2");
    ASSERT_TRUE(realplksr != nullptr);
    EXPECT_TRUE(realplksr->package(AiModelFormat::eNcnn)->fp16);
    EXPECT_TRUE(realplksr->package(AiModelFormat::eNcnn)->fp16Storage);
    const AiModelEntry* samTiny = registry.find("mask-object-sam21-tiny");
    ASSERT_TRUE(samTiny != nullptr);
    EXPECT_FALSE(samTiny->package(AiModelFormat::eNcnn)->fp16);
    EXPECT_TRUE(samTiny->package(AiModelFormat::eNcnn)->fp16Storage);
    const AiModelEntry* bsrgan = registry.find("upscale-bsrgan-x4");
    ASSERT_TRUE(bsrgan != nullptr);
    ASSERT_TRUE(bsrgan->package(AiModelFormat::eNcnn) != nullptr);
    EXPECT_EQ(bsrgan->package(AiModelFormat::eNcnn)->files, (std::vector<std::string> { "model_x4.ncnn.param", "model_x4.ncnn.bin" }));
    EXPECT_EQ(bsrgan->package(AiModelFormat::eOnnx)->files, (std::vector<std::string> { "model_x4.onnx" }));
    const AiModelEntry* bsrganX2 = registry.find("upscale-bsrgan-x2");
    ASSERT_TRUE(bsrganX2 != nullptr);
    EXPECT_EQ(bsrgan->package(AiModelFormat::eOnnx)->package, bsrganX2->package(AiModelFormat::eOnnx)->package);
    EXPECT_NE(bsrgan->package(AiModelFormat::eNcnn)->package, bsrganX2->package(AiModelFormat::eOnnx)->package);
    ASSERT_TRUE(bsrganX2->package(AiModelFormat::eNcnn) != nullptr);
    EXPECT_EQ(bsrganX2->package(AiModelFormat::eNcnn)->package, bsrgan->package(AiModelFormat::eNcnn)->package);
    EXPECT_EQ(bsrganX2->package(AiModelFormat::eNcnn)->files, (std::vector<std::string> { "model_x2.ncnn.param", "model_x2.ncnn.bin" }));
    EXPECT_EQ(bsrgan->downloadSize(), bsrgan->package(AiModelFormat::eOnnx)->size + bsrgan->package(AiModelFormat::eNcnn)->size);
}

TEST(AiModelRegistry, NcnnResolutionOpensTheParamFile)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::filesystem::path models(tmp.path().toStdString());
    const ModelRegistry registry(ModelRegistry::builtinManifest(), models.string());

    const AiModelEntry* entry = registry.find("rawdenoise-nind-bayer");
    ASSERT_TRUE(entry != nullptr);
    const std::filesystem::path package(registry.packageDirectory(*entry->package(AiModelFormat::eNcnn)));
    touch(package / "config.json");
    touch(package / "model_bayer.ncnn.param");
    recordInstall(registry, *entry, AiModelFormat::eNcnn);

    // The weights are absent.
    EXPECT_EQ(registry.resolve("rawdenoise-nind-bayer", AiModelFormat::eNcnn).status, AiModelStatus::eMissing);

    touch(package / "model_bayer.ncnn.bin");
    const AiModelResolution ncnn = registry.resolve("rawdenoise-nind-bayer", AiModelFormat::eNcnn);
    EXPECT_EQ(ncnn.status, AiModelStatus::eInstalled);
    EXPECT_EQ(ncnn.files, (std::vector<std::string> { (package / "model_bayer.ncnn.param").string() }));
    // The other model of the package has its own files.
    EXPECT_EQ(registry.resolve("rawdenoise-nind-linear", AiModelFormat::eNcnn).status, AiModelStatus::eMissing);

    // The ONNX package is still missing, so the model is.
    EXPECT_EQ(registry.resolve("rawdenoise-nind-bayer").status, AiModelStatus::eMissing);
    const std::filesystem::path onnx(registry.packageDirectory(*entry->package(AiModelFormat::eOnnx)));
    touch(onnx / "config.json");
    touch(onnx / "model_bayer.onnx");
    recordInstall(registry, *entry, AiModelFormat::eOnnx);
    const AiModelResolution installed = registry.resolve("rawdenoise-nind-bayer");
    EXPECT_EQ(installed.status, AiModelStatus::eInstalled);
    // With AI disabled ncnn finds no GPU, so the model runs in its ONNX format.
    EXPECT_EQ(installed.format, AiModelFormat::eOnnx);
    EXPECT_EQ(installed.files, (std::vector<std::string> { (onnx / "model_bayer.onnx").string() }));
}

TEST(AiModelRegistry, FlagsFp16PerModel)
{
    QJsonObject packages = bothFormats();
    QJsonObject ncnn = ncnnPackage();
    ncnn.insert(QStringLiteral("fp16"), true);
    packages.insert(QStringLiteral("ncnn"), ncnn);
    const ModelRegistry registry(manifest(QJsonArray { validEntry("a", packages) }), "/nonexistent");

    ASSERT_EQ(registry.models().size(), 1u);
    const AiModelPackageRef* parsed = registry.models().front().package(AiModelFormat::eNcnn);
    ASSERT_TRUE(parsed != nullptr);
    EXPECT_TRUE(parsed->fp16);
    EXPECT_FALSE(parsed->fp16Storage);
}

TEST(AiModelRegistry, ByTask)
{
    const ModelRegistry registry(ModelRegistry::builtinManifest(), "/nonexistent");

    EXPECT_EQ(registry.byTask(AiModelTask::eMaskObject),
              (std::vector<std::string> { "mask-object-segnext-b2hq", "mask-object-sam21-tiny", "mask-object-sam21-small", "mask-object-sam21-base-plus" }));
    EXPECT_EQ(registry.byTask(AiModelTask::eDenoise), (std::vector<std::string> { "denoise-nind", "denoise-nafnet" }));
    EXPECT_EQ(registry.byTask(AiModelTask::eDenoiseRawBayer), (std::vector<std::string> { "rawdenoise-nind-bayer" }));
    EXPECT_EQ(registry.byTask(AiModelTask::eDenoiseLinear), (std::vector<std::string> { "rawdenoise-nind-linear" }));
    EXPECT_EQ(registry.byTask(AiModelTask::eUpscale2x), (std::vector<std::string> { "upscale-realplksr-x2", "upscale-bsrgan-x2" }));
    EXPECT_EQ(registry.byTask(AiModelTask::eUpscale4x), (std::vector<std::string> { "upscale-realplksr-x4", "upscale-bsrgan-x4" }));
    EXPECT_EQ(registry.byTask(AiModelTask::eOpticalFlow), (std::vector<std::string> { "optical-flow-searaft-m" }));

    // Every model offered for a task runs in both formats, except flow, which has no ncnn conversion yet.
    for (AiModelTask task : { AiModelTask::eMaskObject, AiModelTask::eDenoise, AiModelTask::eDenoiseRawBayer,
                              AiModelTask::eDenoiseLinear, AiModelTask::eUpscale2x, AiModelTask::eUpscale4x, AiModelTask::eOpticalFlow }) {
        for (const std::string& id : registry.byTask(task)) {
            SCOPED_TRACE(id);
            const AiModelEntry* entry = registry.find(id);
            ASSERT_TRUE(entry != nullptr);
            EXPECT_TRUE(entry->package(AiModelFormat::eOnnx) != nullptr);
            EXPECT_EQ(entry->package(AiModelFormat::eNcnn) != nullptr, task != AiModelTask::eOpticalFlow);
        }
    }
    for (const std::string& id : registry.byTask(AiModelTask::eMaskObject)) {
        SCOPED_TRACE(id);
        const bool sam = id.find("sam21") != std::string::npos;
        for (AiModelFormat format : { AiModelFormat::eOnnx, AiModelFormat::eNcnn }) {
            const std::vector<std::string>& files = registry.find(id)->package(format)->files;
            EXPECT_EQ(std::count(files.begin(), files.end(), std::string("prompt_encoder.bin")), sam ? 1 : 0);
        }
    }
    const AiModelEntry* searaft = registry.find("optical-flow-searaft-m");
    ASSERT_TRUE(searaft != nullptr);
    EXPECT_EQ(searaft->package(AiModelFormat::eOnnx)->files, (std::vector<std::string> { "model_i2.onnx", "model_i4.onnx", "model_i8.onnx" }));

    const AiModelEntry* mask = registry.defaultFor(AiModelTask::eMaskObject);
    ASSERT_TRUE(mask != nullptr);
    EXPECT_EQ(mask->id, "mask-object-segnext-b2hq");
    const AiModelEntry* upscale = registry.defaultFor(AiModelTask::eUpscale4x);
    ASSERT_TRUE(upscale != nullptr);
    EXPECT_EQ(upscale->id, "upscale-realplksr-x4");
    const AiModelEntry* flow = registry.defaultFor(AiModelTask::eOpticalFlow);
    ASSERT_TRUE(flow != nullptr);
    EXPECT_EQ(flow->id, "optical-flow-searaft-m");
    EXPECT_EQ(flow->weightsLicence, "BSD-3-Clause");
}

TEST(AiModelRegistry, TaskNamesRoundTrip)
{
    for (AiModelTask task : { AiModelTask::eMaskObject, AiModelTask::eDenoise, AiModelTask::eDenoiseRawBayer,
                              AiModelTask::eDenoiseLinear, AiModelTask::eUpscale2x, AiModelTask::eUpscale4x, AiModelTask::eOpticalFlow }) {
        const std::optional<AiModelTask> back = aiModelTaskFromName(aiModelTaskName(task));
        ASSERT_TRUE(back.has_value());
        EXPECT_EQ(*back, task);
    }
    EXPECT_FALSE(aiModelTaskFromName("mask").has_value());
}

TEST(AiModelRegistry, PackageSharedByVariants)
{
    const ModelRegistry registry(ModelRegistry::builtinManifest(), "/nonexistent");
    const AiModelEntry* bayer = registry.find("rawdenoise-nind-bayer");
    ASSERT_TRUE(bayer != nullptr);

    const std::set<std::string> both { "rawdenoise-nind-bayer", "rawdenoise-nind-linear" };
    EXPECT_EQ(idsOf(registry.packageModels(*bayer, AiModelFormat::eOnnx)), both);
    EXPECT_EQ(idsOf(registry.packageModels(*bayer, AiModelFormat::eNcnn)), both);
    EXPECT_EQ(idsOf(registry.packageModels(*bayer)), both);
}

TEST(AiModelRegistry, SharesPackagesPerFormat)
{
    // a and b share their ONNX package; only a has an ncnn package.
    QJsonObject bOnly { { QStringLiteral("onnx"), onnxPackage() } };
    const ModelRegistry registry(manifest(QJsonArray { validEntry("a", bothFormats()), validEntry("b", bOnly) }), "/nonexistent");
    const AiModelEntry* a = registry.find("a");
    const AiModelEntry* b = registry.find("b");
    ASSERT_TRUE(a != nullptr);
    ASSERT_TRUE(b != nullptr);

    EXPECT_EQ(idsOf(registry.packageModels(*a, AiModelFormat::eOnnx)), (std::set<std::string> { "a", "b" }));
    EXPECT_EQ(idsOf(registry.packageModels(*a, AiModelFormat::eNcnn)), (std::set<std::string> { "a" }));
    EXPECT_TRUE(registry.packageModels(*b, AiModelFormat::eNcnn).empty());
    EXPECT_EQ(idsOf(registry.packageModels(*a)), (std::set<std::string> { "a", "b" }));
    EXPECT_EQ(idsOf(registry.packageModels(*b)), (std::set<std::string> { "a", "b" }));
    EXPECT_EQ(registry.packageDirectory(*a->package(AiModelFormat::eOnnx)), registry.packageDirectory(*b->package(AiModelFormat::eOnnx)));
}

TEST(AiModelRegistry, ResolvesPerFormat)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::filesystem::path models(tmp.path().toStdString());
    QJsonObject onnxOnly { { QStringLiteral("onnx"), onnxPackage("pb") } };
    const ModelRegistry registry(manifest(QJsonArray { validEntry("a", bothFormats()), validEntry("b", onnxOnly) }), models.string());

    touch(models / "pa.ncnn" / "config.json");
    touch(models / "pa.ncnn" / "model.ncnn.param");
    touch(models / "pa.ncnn" / "model.ncnn.bin");
    recordInstall(registry, *registry.find("a"), AiModelFormat::eNcnn);

    const AiModelResolution ncnn = registry.resolve("a", AiModelFormat::eNcnn);
    EXPECT_EQ(ncnn.status, AiModelStatus::eInstalled);
    EXPECT_EQ(ncnn.format, AiModelFormat::eNcnn);
    ASSERT_TRUE(ncnn.package != nullptr);
    EXPECT_EQ(ncnn.package->package, "pa.ncnn");
    EXPECT_EQ(ncnn.directory, (models / "pa.ncnn").string());
    EXPECT_EQ(ncnn.files, (std::vector<std::string> { (models / "pa.ncnn" / "model.ncnn.param").string() }));

    const AiModelResolution onnx = registry.resolve("a", AiModelFormat::eOnnx);
    EXPECT_EQ(onnx.status, AiModelStatus::eMissing);
    EXPECT_EQ(onnx.format, AiModelFormat::eOnnx);
    EXPECT_EQ(onnx.files, (std::vector<std::string> { (models / "pa" / "model.onnx").string() }));

    // Half installed is missing, and still names the files the model runs from.
    const AiModelResolution partial = registry.resolve("a");
    EXPECT_EQ(partial.status, AiModelStatus::eMissing);
    EXPECT_EQ(partial.format, AiModelFormat::eOnnx);
    EXPECT_EQ(partial.files, onnx.files);

    touch(models / "pa" / "config.json");
    touch(models / "pa" / "model.onnx");
    recordInstall(registry, *registry.find("a"), AiModelFormat::eOnnx);
    EXPECT_EQ(registry.resolve("a").status, AiModelStatus::eInstalled);
    EXPECT_EQ(registry.resolve("a", AiModelFormat::eOnnx).status, AiModelStatus::eInstalled);

    // A format the model has no package for.
    const AiModelResolution absent = registry.resolve("b", AiModelFormat::eNcnn);
    EXPECT_EQ(absent.status, AiModelStatus::eMissing);
    EXPECT_TRUE(absent.package == nullptr);
    EXPECT_TRUE(absent.files.empty());
    EXPECT_EQ(registry.resolve("b").format, AiModelFormat::eOnnx);
}

TEST(AiModelRegistry, ResolvesInstalledMissingAndUnknown)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::filesystem::path models(tmp.path().toStdString());
    const ModelRegistry registry(ModelRegistry::builtinManifest(), models.string());

    const std::filesystem::path package = models / "upscale-realplksr";
    touch(package / "config.json");
    touch(package / "model_x2.onnx");
    recordInstall(registry, *registry.find("upscale-realplksr-x2"), AiModelFormat::eOnnx);
    // Installed means every format the model is published in.
    EXPECT_EQ(registry.resolve("upscale-realplksr-x2").status, AiModelStatus::eMissing);
    const std::filesystem::path ncnnPackage = models / "upscale-realplksr.ncnn";
    touch(ncnnPackage / "config.json");
    touch(ncnnPackage / "model_x2.ncnn.param");
    touch(ncnnPackage / "model_x2.ncnn.bin");
    recordInstall(registry, *registry.find("upscale-realplksr-x2"), AiModelFormat::eNcnn);

    const AiModelResolution installed = registry.resolve("upscale-realplksr-x2");
    EXPECT_EQ(installed.status, AiModelStatus::eInstalled);
    ASSERT_TRUE(installed.entry != nullptr);
    EXPECT_EQ(installed.format, AiModelFormat::eOnnx);
    EXPECT_EQ(installed.directory, package.string());
    EXPECT_EQ(installed.files, (std::vector<std::string> { (package / "model_x2.onnx").string() }));

    // Same package, but its own file is absent.
    const AiModelResolution partial = registry.resolve("upscale-realplksr-x4");
    EXPECT_EQ(partial.status, AiModelStatus::eMissing);
    EXPECT_EQ(partial.directory, package.string());

    const AiModelResolution missing = registry.resolve("mask-object-segnext-b2hq");
    EXPECT_EQ(missing.status, AiModelStatus::eMissing);
    ASSERT_TRUE(missing.entry != nullptr);
    EXPECT_EQ(missing.files.size(), 2u);

    const AiModelResolution unknown = registry.resolve("no-such-model");
    EXPECT_EQ(unknown.status, AiModelStatus::eUnknown);
    EXPECT_TRUE(unknown.entry == nullptr);
}

TEST(AiModelRegistry, DataFilesCountTowardsInstalledButAreNotOpened)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::filesystem::path models(tmp.path().toStdString());
    const ModelRegistry registry(ModelRegistry::builtinManifest(), models.string());
    const AiModelEntry* entry = registry.find("mask-object-sam21-tiny");
    ASSERT_TRUE(entry != nullptr);

    const std::filesystem::path onnx(registry.packageDirectory(*entry->package(AiModelFormat::eOnnx)));
    touch(onnx / "config.json");
    touch(onnx / "encoder.onnx");
    touch(onnx / "decoder.onnx");
    recordInstall(registry, *entry, AiModelFormat::eOnnx);
    EXPECT_EQ(registry.resolve("mask-object-sam21-tiny", AiModelFormat::eOnnx).status, AiModelStatus::eMissing);

    touch(onnx / "prompt_encoder.bin");
    const AiModelResolution resolved = registry.resolve("mask-object-sam21-tiny", AiModelFormat::eOnnx);
    EXPECT_EQ(resolved.status, AiModelStatus::eInstalled);
    EXPECT_EQ(resolved.files, (std::vector<std::string> { (onnx / "encoder.onnx").string(), (onnx / "decoder.onnx").string() }));

    const std::filesystem::path ncnn(registry.packageDirectory(*entry->package(AiModelFormat::eNcnn)));
    EXPECT_EQ(registry.resolve("mask-object-sam21-tiny", AiModelFormat::eNcnn).files,
              (std::vector<std::string> { (ncnn / "encoder.ncnn.param").string(), (ncnn / "decoder.ncnn.param").string() }));
    EXPECT_EQ(aiOnnxCounterpart(*entry, (ncnn / "decoder.ncnn.param").string()), (onnx / "decoder.onnx").string());
    EXPECT_EQ(aiOnnxCounterpart(*entry, (ncnn / "prompt_encoder.bin").string()), std::string());
}

TEST(AiModelRegistry, InstalledNeedsARecordOfTheManifestsSha256)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::filesystem::path models(tmp.path().toStdString());
    QJsonObject package = onnxPackage();
    const std::string sha256(64, 'a');
    package.insert(QStringLiteral("sha256"), QString::fromStdString(sha256));
    const ModelRegistry registry(manifest(QJsonArray { validEntry("a", QJsonObject { { QStringLiteral("onnx"), package } }) }), models.string());

    const std::filesystem::path directory = models / "pa";
    touch(directory / "config.json");
    touch(directory / "model.onnx");
    EXPECT_EQ(readInstallRecord(directory.string()), std::string());
    EXPECT_EQ(registry.resolve("a").status, AiModelStatus::eMissing) << "no record";
    EXPECT_EQ(registry.status("a"), AiModelStatus::eMissing);

    writeInstallRecord(directory.string(), std::string(64, 'b'));
    EXPECT_EQ(registry.resolve("a").status, AiModelStatus::eMissing) << "another release's package";
    EXPECT_EQ(registry.status("a"), AiModelStatus::eMissing);

    writeInstallRecord(directory.string(), sha256);
    EXPECT_EQ(readInstallRecord(directory.string()), sha256);
    EXPECT_EQ(registry.resolve("a").status, AiModelStatus::eInstalled);
    EXPECT_EQ(registry.status("a"), AiModelStatus::eInstalled);

    std::ofstream(directory / kInstallRecordName) << "  " << sha256 << "\r\n";
    EXPECT_EQ(registry.resolve("a").status, AiModelStatus::eInstalled) << "whitespace around the digest";

    std::filesystem::remove(directory / kInstallRecordName);
    EXPECT_EQ(registry.resolve("a").status, AiModelStatus::eMissing);
}

TEST(AiModelRegistry, RefusesMalformedManifests)
{
    EXPECT_NO_THROW(ModelRegistry(manifest(QJsonArray { validEntry() }), "/nonexistent"));
    EXPECT_NO_THROW(ModelRegistry(manifest(QJsonArray { validEntry("a", bothFormats()) }), "/nonexistent"));
    EXPECT_NO_THROW(ModelRegistry(manifestWithPackage("onnx", "files", QJsonArray { QStringLiteral("model.onnx"), QStringLiteral("weights.bin") }), "/nonexistent"));
    EXPECT_NO_THROW(ModelRegistry(manifestWithPackage("ncnn", "files", QJsonArray { QStringLiteral("model.ncnn.param"), QStringLiteral("model.ncnn.bin"), QStringLiteral("weights.bin") }), "/nonexistent"));
    EXPECT_THROW(ModelRegistry("not json", "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifest(QJsonArray { validEntry() }, 1), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifest(QJsonArray { validEntry() }, 2), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifest(QJsonArray { validEntry() }, 4), "/nonexistent"), ModelRegistryError);

    // A schema 2 entry, with its package fields on the model.
    QJsonObject flat = validEntry();
    flat.remove(QStringLiteral("packages"));
    const QJsonObject flatPackage = onnxPackage();
    for (auto it = flatPackage.constBegin(); it != flatPackage.constEnd(); ++it) {
        flat.insert(it.key(), it.value());
    }
    EXPECT_THROW(ModelRegistry(manifest(QJsonArray { flat }, 2), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifest(QJsonArray { flat }), "/nonexistent"), ModelRegistryError);

    EXPECT_THROW(ModelRegistry(manifestWith("packages", QJsonObject {}), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifestWith("packages", QJsonObject { { QStringLiteral("ncnn"), ncnnPackage() } }), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifestWith("packages", QJsonObject { { QStringLiteral("onnx"), onnxPackage() }, { QStringLiteral("tflite"), onnxPackage("pt") } }), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifestWith("packages", QJsonArray {}), "/nonexistent"), ModelRegistryError);

    EXPECT_THROW(ModelRegistry(manifestWithPackage("onnx", "files", QJsonArray { QStringLiteral("model.ncnn.param"), QStringLiteral("model.ncnn.bin") }), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifestWithPackage("onnx", "files", QJsonArray { QStringLiteral("model.ncnn.bin") }), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifestWithPackage("onnx", "files", QJsonArray { QStringLiteral("model.pt") }), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifestWithPackage("onnx", "files", QJsonArray { QStringLiteral("../escape.onnx") }), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifestWithPackage("ncnn", "files", QJsonArray { QStringLiteral("model.onnx") }), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifestWithPackage("ncnn", "files", QJsonArray { QStringLiteral("model.ncnn.param") }), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifestWithPackage("onnx", "fp16", true), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifestWithPackage("ncnn", "fp16", QStringLiteral("yes")), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifestWithPackage("onnx", "sha256", QStringLiteral("abc")), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifestWithPackage("ncnn", "package", QStringLiteral("a/b")), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifestWithPackage("onnx", "url", QJsonValue()), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifestWithPackage("ncnn", "size", 0), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifestWith("task", QStringLiteral("mask")), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifest(QJsonArray { validEntry(), validEntry() }), "/nonexistent"), ModelRegistryError);

    // One package name for two formats.
    EXPECT_THROW(ModelRegistry(manifest(QJsonArray { validEntry("a", bothFormats("pa", "pa")) }), "/nonexistent"), ModelRegistryError);
    EXPECT_THROW(ModelRegistry(manifest(QJsonArray { validEntry("a"), validEntry("b", QJsonObject { { QStringLiteral("onnx"), onnxPackage("pb") }, { QStringLiteral("ncnn"), ncnnPackage("pa") } }) }), "/nonexistent"), ModelRegistryError);

    // A shared package must have the same download in every model.
    QJsonObject other = validEntry("b", QJsonObject { { QStringLiteral("onnx"), packageObject("pa", QJsonArray { QStringLiteral("model.onnx") }, 2) } });
    EXPECT_THROW(ModelRegistry(manifest(QJsonArray { validEntry(), other }), "/nonexistent"), ModelRegistryError);
}
