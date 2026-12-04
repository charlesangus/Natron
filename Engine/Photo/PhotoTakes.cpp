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

#include "PhotoTakes.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <map>
#include <set>
#include <system_error>

#include <QString>

#include <ofxImageEffect.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CLArgs.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/IO/RenderOutput.h"
#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"

NATRON_NAMESPACE_ENTER

const char* const kPhotoTemplateImagePlaceholder = "{image}";

namespace {
const char kProjectExtension[] = ".ntpz";
const std::size_t kMinVersionDigits = 3;
const std::size_t kMaxVersionDigits = 9;

bool
isNameChar(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

bool
allDigits(const std::string& s)
{
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// "v001" and longer; the number must not be zero or overflow.
bool
parseVersionToken(const std::string& token, int* version)
{
    if (token.size() < 1 + kMinVersionDigits || token.size() > 1 + kMaxVersionDigits || token[0] != 'v') {
        return false;
    }
    const std::string digits = token.substr(1);
    if (!allDigits(digits)) {
        return false;
    }
    const int value = std::stoi(digits);
    if (value < 1) {
        return false;
    }
    *version = value;
    return true;
}

// rest is what follows "<image>.": "[take.]v001.ntpz".
bool
parseSuffix(const std::string& rest, std::string* take, int* version)
{
    const std::string ext = kProjectExtension;
    if (rest.size() <= ext.size() || rest.compare(rest.size() - ext.size(), ext.size(), ext) != 0) {
        return false;
    }
    const std::string core = rest.substr(0, rest.size() - ext.size());
    const std::size_t dot = core.rfind('.');
    if (dot == std::string::npos) {
        take->clear();
        return parseVersionToken(core, version);
    }
    const std::string name = core.substr(0, dot);
    if (!TakeName::isValidTakeName(name)) {
        return false;
    }
    if (!parseVersionToken(core.substr(dot + 1), version)) {
        return false;
    }
    *take = name;
    return true;
}
} // namespace

bool
TakeName::isValidTakeName(const std::string& name)
{
    if (name.empty() || !std::all_of(name.begin(), name.end(), isNameChar)) {
        return false;
    }
    return !(name[0] == 'v' && allDigits(name.substr(1)));
}

std::string
TakeName::format() const
{
    char number[16];
    std::snprintf(number, sizeof(number), "%0*d", static_cast<int>(kMinVersionDigits), version);
    std::string out = imagePath + ".";
    if (!take.empty()) {
        out += take + ".";
    }
    return out + "v" + number + kProjectExtension;
}

bool
TakeName::parse(const std::string& path, const std::vector<std::string>& knownImageNames, TakeName* out)
{
    const std::size_t slash = path.find_last_of("/\\");
    const std::string dir = slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
    const std::string file = slash == std::string::npos ? path : path.substr(slash + 1);

    std::string take;
    int version = 0;
    if (knownImageNames.empty()) {
        const std::string ext = kProjectExtension;
        if (file.size() <= ext.size() || file.compare(file.size() - ext.size(), ext.size(), ext) != 0) {
            return false;
        }
        std::string core = file.substr(0, file.size() - ext.size());
        const std::size_t versionDot = core.rfind('.');
        if (versionDot == std::string::npos || versionDot == 0 || !parseVersionToken(core.substr(versionDot + 1), &version)) {
            return false;
        }
        core.resize(versionDot);
        const std::size_t takeDot = core.rfind('.');
        std::string image = core;
        if (takeDot != std::string::npos && takeDot > 0 && TakeName::isValidTakeName(core.substr(takeDot + 1))) {
            take = core.substr(takeDot + 1);
            image = core.substr(0, takeDot);
        }
        out->imagePath = dir + image;
        out->take = take;
        out->version = version;
        return true;
    }

    const std::string* best = nullptr;
    std::string bestTake;
    int bestVersion = 0;
    for (const std::string& name : knownImageNames) {
        if (name.empty() || file.size() <= name.size() + 1 || file.compare(0, name.size(), name) != 0 || file[name.size()] != '.') {
            continue;
        }
        if (best && best->size() >= name.size()) {
            continue;
        }
        std::string t;
        int v = 0;
        if (parseSuffix(file.substr(name.size() + 1), &t, &v)) {
            best = &name;
            bestTake = t;
            bestVersion = v;
        }
    }
    if (!best) {
        return false;
    }
    out->imagePath = dir + *best;
    out->take = bestTake;
    out->version = bestVersion;
    return true;
}

std::map<std::string, std::vector<TakeVersions>>
groupTakeFiles(const std::vector<std::string>& fileNames, const std::vector<std::string>& imageNames)
{
    const std::set<std::string> images(imageNames.begin(), imageNames.end());
    struct Found {
        std::vector<int> versions;
        std::string latestFile;
        int latestVersion = 0;
    };
    std::map<std::string, std::map<std::string, Found>> byImage;
    for (const std::string& file : fileNames) {
        // Longest image name first, as TakeName::parse prefers; only a '.' can end an image name.
        for (std::size_t dot = file.rfind('.'); dot != std::string::npos && dot > 0; dot = file.rfind('.', dot - 1)) {
            const std::string image = file.substr(0, dot);
            if (!images.count(image)) {
                continue;
            }
            TakeName parsed;
            if (TakeName::parse(file, std::vector<std::string>(1, image), &parsed)) {
                Found& found = byImage[image][parsed.take];
                found.versions.push_back(parsed.version);
                if (parsed.version > found.latestVersion) {
                    found.latestVersion = parsed.version;
                    found.latestFile = file;
                }
                break;
            }
        }
    }
    std::map<std::string, std::vector<TakeVersions>> result;
    for (std::map<std::string, std::map<std::string, Found>>::iterator img = byImage.begin(); img != byImage.end(); ++img) {
        std::vector<TakeVersions>& takes = result[img->first];
        for (std::map<std::string, Found>::iterator it = img->second.begin(); it != img->second.end(); ++it) {
            std::sort(it->second.versions.begin(), it->second.versions.end());
            it->second.versions.erase(std::unique(it->second.versions.begin(), it->second.versions.end()), it->second.versions.end());
            TakeVersions tv;
            tv.take = it->first;
            tv.versions = it->second.versions;
            tv.latestFile = it->second.latestFile;
            takes.push_back(tv);
        }
    }
    return result;
}

std::vector<TakeVersions>
listTakes(const std::string& imagePath)
{
    namespace fs = std::filesystem;
    const fs::path image(imagePath);
    const std::string imageName = image.filename().string();
    if (imageName.empty()) {
        return std::vector<TakeVersions>();
    }
    fs::path dir = image.parent_path();
    if (dir.empty()) {
        dir = ".";
    }
    std::vector<std::string> files;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fec;
        if (it->is_regular_file(fec)) {
            files.push_back(it->path().filename().string());
        }
    }
    return groupTakeFiles(files, std::vector<std::string>(1, imageName))[imageName];
}

namespace {
// An app instance with a project of its own, discarded on destruction. The user's instances
// are never touched, apart from the top-level marker that creating an instance moves.
class ScratchApp {
public:
    ScratchApp()
    {
        const AppInstancePtr top = appPTR->getTopLevelInstance();
        _previousTopLevel = top ? top->getAppID() : -1;
        _app = appPTR->newBackgroundInstance(CLArgs(), true);
    }

    ~ScratchApp()
    {
        if (!_app) {
            return;
        }
        const int id = _app->getAppID();
        _app->getProject()->reset(false, true);
        _app.reset();
        appPTR->removeInstance(id);
        if (_previousTopLevel != -1 && appPTR->getAppInstance(_previousTopLevel)) {
            appPTR->setAsTopLevelInstance(_previousTopLevel);
        }
    }

    ScratchApp(const ScratchApp&) = delete;
    ScratchApp& operator=(const ScratchApp&) = delete;

    const AppInstancePtr& app() const { return _app; }

private:
    AppInstancePtr _app;
    int _previousTopLevel = -1;
};

std::string
readFileName(const NodePtr& node, KnobFile** knob)
{
    KnobIPtr k = node->getKnobByName(kOfxImageEffectFileParamName);
    *knob = dynamic_cast<KnobFile*>(k.get());
    return *knob ? (*knob)->getValue() : std::string();
}

std::string
buildDefaultGraph(const AppInstancePtr& app, const std::string& imagePath)
{
    const ProjectPtr project = app->getProject();
    CreateNodeArgs readArgs(PLUGINID_NATRON_READ, project);
    NodePtr read = app->createReader(imagePath, readArgs);
    CreateNodeArgs outArgs(PLUGINID_NATRON_RENDEROUTPUT, project);
    NodePtr output = app->createNode(outArgs);
    CreateNodeArgs viewerArgs(PLUGINID_NATRON_VIEWER, project);
    NodePtr viewer = app->createNode(viewerArgs);
    if (!read || !output || !viewer) {
        return "Cannot create the default take graph";
    }
    if (!output->connectInput(read, 0) || !viewer->connectInput(output, 0)) {
        return "Cannot connect the default take graph";
    }
    return std::string();
}

std::string
repointTemplateReads(const AppInstancePtr& app, const std::string& imagePath)
{
    NodesList nodes;
    app->getProject()->getNodes_recursive(nodes, true);
    std::vector<KnobFile*> placeholders;
    std::vector<KnobFile*> all;
    for (const NodePtr& node : nodes) {
        if (!node || !node->getEffectInstance() || !node->getEffectInstance()->isReader()) {
            continue;
        }
        KnobFile* knob = nullptr;
        const std::string value = readFileName(node, &knob);
        if (!knob) {
            continue;
        }
        all.push_back(knob);
        if (value.empty() || value == kPhotoTemplateImagePlaceholder) {
            placeholders.push_back(knob);
        }
    }
    if (all.empty()) {
        return "The photo default template has no Read node";
    }
    if (placeholders.empty() && all.size() == 1) {
        placeholders = all;
    }
    if (placeholders.empty()) {
        return std::string("The photo default template has several Read nodes and none with an empty file or ") + kPhotoTemplateImagePlaceholder;
    }
    for (KnobFile* knob : placeholders) {
        knob->setValue(imagePath);
    }
    return std::string();
}
} // namespace

std::string
createTake(const std::string& imagePath, const std::string& takeName, const std::string& templatePath, TakeName* created)
{
    namespace fs = std::filesystem;
    if (!takeName.empty() && !TakeName::isValidTakeName(takeName)) {
        return "\"" + takeName + "\" is not a take name: use letters, digits, _ and -, and not v followed by digits";
    }
    std::error_code ec;
    const fs::path image = fs::absolute(fs::path(imagePath), ec);
    if (ec || !fs::is_regular_file(image, ec)) {
        return "The image " + imagePath + " does not exist";
    }
    TakeName name;
    name.imagePath = image.string();
    name.take = takeName;
    name.version = 1;
    for (const TakeVersions& tv : listTakes(name.imagePath)) {
        if (tv.take == takeName) {
            return std::string(takeName.empty() ? "The image" : "The take") + " already has a project: " + name.format();
        }
    }

    QString target;
    if (!templatePath.empty()) {
        Project::OpenTarget open;
        QString refusal;
        if (!Project::classifyOpenTarget(QString::fromStdString(templatePath), &open, &refusal)) {
            return refusal.toStdString();
        }
        target = open.source;
    }

    ScratchApp scratch;
    if (!scratch.app()) {
        return "Cannot create a project for the take";
    }
    const ProjectPtr project = scratch.app()->getProject();
    std::string error;
    if (target.isEmpty()) {
        error = buildDefaultGraph(scratch.app(), name.imagePath);
    } else if (!project->loadProject(QString(), target)) {
        error = "Cannot load the photo default template " + templatePath;
    } else {
        error = repointTemplateReads(scratch.app(), name.imagePath);
    }
    if (!error.empty()) {
        return error;
    }

    const std::string file = name.format();
    const fs::path filePath(file);
    QString savedPath;
    const QString dir = QString::fromStdString(filePath.parent_path().string() + "/");
    bool exists = false;
    if (!project->saveNewProject(dir, QString::fromStdString(filePath.filename().string()), &savedPath, &exists) || !fs::exists(filePath, ec)) {
        return exists ? std::string(takeName.empty() ? "The image" : "The take") + " already has a project: " + file : "Cannot save " + file;
    }
    if (created) {
        *created = name;
    }
    return std::string();
}

std::string
createTake(PhotoCatalog& catalog, std::int64_t imageId, const std::string& takeName, TakeName* created)
{
    std::string imagePath;
    std::string error = catalog.imagePath(imageId, &imagePath);
    if (!error.empty()) {
        return error;
    }
    error = createTake(imagePath, takeName, appPTR->getCurrentSettings()->getPhotoDefaultTemplate(), created);
    if (!error.empty()) {
        return error;
    }
    return catalog.setTakeLatestVersion(imageId, takeName, 1);
}

bool
parseTakeProjectFile(const std::string& path, TakeName* take)
{
    namespace fs = std::filesystem;
    TakeName shape;
    if (!TakeName::parse(path, std::vector<std::string>(), &shape)) {
        return false;
    }
    const fs::path dir = fs::path(path).parent_path();
    std::vector<std::string> names;
    std::error_code ec;
    for (fs::directory_iterator it(dir.empty() ? fs::path(".") : dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fec;
        const std::string name = it->path().filename().string();
        if (it->is_regular_file(fec) && (name.size() < 5 || name.compare(name.size() - 5, 5, kProjectExtension) != 0)) {
            names.push_back(name);
        }
    }
    if (names.empty()) {
        return false;
    }
    return TakeName::parse(path, names, take);
}

namespace {
std::string
recordedPathOf(const std::string& imagePath)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path image(imagePath);
    const fs::path dir = fs::weakly_canonical(image.parent_path(), ec);
    return ec ? imagePath : (dir / image.filename()).string();
}

int
latestOnDisk(const TakeName& take)
{
    int latest = take.version;
    for (const TakeVersions& tv : listTakes(take.imagePath)) {
        if (tv.take == take.take && !tv.versions.empty()) {
            latest = std::max(latest, tv.versions.back());
        }
    }
    return latest;
}

// A new version or take is published without replacing: *exists reports a file that was already there, or appeared
// during the save, so the caller can pick another number or refuse.
std::string
writeTake(const AppInstancePtr& app, const TakeName& name, bool* exists = nullptr)
{
    namespace fs = std::filesystem;
    const fs::path file(name.format());
    const std::string dir = file.parent_path().string() + "/";
    QString savedPath;
    std::error_code ec;
    bool taken = false;
    const QString qdir = QString::fromStdString(dir);
    const QString qname = QString::fromStdString(file.filename().string());
    const bool saved = exists ? app->getProject()->saveNewProject(qdir, qname, &savedPath, &taken) : app->getProject()->saveProject(qdir, qname, &savedPath);
    if (exists) {
        *exists = taken;
    }
    if (taken) {
        return "Cannot save " + file.string() + ": it already exists";
    }
    if (!saved || !fs::exists(file, ec)) {
        return "Cannot save " + file.string();
    }
    app->setCurrentTake(name);

    return recordTakeSaved(app, name);
}
} // namespace

std::string
recordTakeSaved(const AppInstancePtr& app, const TakeName& take)
{
    const std::shared_ptr<PhotoCatalog> catalog = app->getPhotoCatalog();
    if (!catalog || !catalog->isOpen()) {
        return std::string();
    }
    std::int64_t imageId = 0;
    std::string error = catalog->imageIdForPath(recordedPathOf(take.imagePath), &imageId);
    if (!error.empty() || imageId == 0) {
        return error;
    }
    return catalog->setTakeLatestVersion(imageId, take.take, latestOnDisk(take), nullptr, true);
}

std::string
openTake(const AppInstancePtr& app, const std::string& imagePath, const std::string& take, AppInstancePtr* opened)
{
    namespace fs = std::filesystem;
    if (opened) {
        opened->reset();
    }
    std::error_code ec;
    TakeName name;
    name.imagePath = fs::absolute(fs::path(imagePath), ec).string();
    name.take = take;
    for (const TakeVersions& tv : listTakes(name.imagePath)) {
        if (tv.take == take && !tv.versions.empty()) {
            name.version = tv.versions.back();
        }
    }
    if (name.version < 1) {
        return std::string(take.empty() ? "The image" : "The take") + " has no project beside " + imagePath;
    }
    // Closing first keeps the take in this window: the GUI loadProject opens another window for a non-empty project,
    // and resetProject is where a modified project asks to be saved and can be cancelled.
    if (!app->resetProject()) {
        return "Opening the take was cancelled";
    }
    const AppInstancePtr result = app->loadProject(name.format());
    if (!result) {
        return "Cannot open " + name.format();
    }
    result->setCurrentTake(name);
    if (result != app) {
        result->setPhotoCatalog(app->getPhotoCatalog());
    }
    if (opened) {
        *opened = result;
    }
    return std::string();
}

std::string
saveTake(const AppInstancePtr& app)
{
    TakeName name;
    if (!app->getCurrentTake(&name)) {
        return "The open project is not a photo take";
    }
    return writeTake(app, name);
}

std::string
versionUpTake(const AppInstancePtr& app, TakeName* saved)
{
    namespace fs = std::filesystem;
    TakeName name;
    if (!app->getCurrentTake(&name)) {
        return "The open project is not a photo take";
    }
    name.version = latestOnDisk(name);
    for (;;) {
        ++name.version;
        bool exists = false;
        const std::string error = writeTake(app, name, &exists);
        if (exists) {
            continue;
        }
        if (error.empty() && saved) {
            *saved = name;
        }
        return error;
    }
}

std::string
saveAsTake(const AppInstancePtr& app, const std::string& takeName, TakeName* saved)
{
    TakeName name;
    if (!app->getCurrentTake(&name)) {
        return "The open project is not a photo take";
    }
    if (!TakeName::isValidTakeName(takeName)) {
        return "\"" + takeName + "\" is not a take name: use letters, digits, _ and -, and not v followed by digits";
    }
    for (const TakeVersions& tv : listTakes(name.imagePath)) {
        if (tv.take == takeName) {
            return "The take \"" + takeName + "\" already exists";
        }
    }
    name.take = takeName;
    name.version = 1;
    bool exists = false;
    std::string error = writeTake(app, name, &exists);
    if (exists) {
        error = "The take \"" + takeName + "\" already exists";
    }
    if (error.empty() && saved) {
        *saved = name;
    }
    return error;
}

NATRON_NAMESPACE_EXIT
