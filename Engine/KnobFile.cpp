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

#include "KnobFile.h"

#include <cassert>
#include <functional>
#include <set>
#include <sstream> // stringstream
#include <stdexcept>
#include <utility>

#include <QCoreApplication>
#include <QDebug>
#include <QMutexLocker>
#include <QStringList>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/EngineFwd.h"
#include "Engine/FileStampRegistry.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Project.h"
#include "Engine/RFV.h"
#include "Engine/RenderContext.h"
#include "Engine/StringAnimationManager.h"
#include "Engine/Transform.h"
#include "Engine/ViewIdx.h"

#include <SequenceParsing.h>
#include "Global/QtCompat.h"

NATRON_NAMESPACE_ENTER

//using std::make_pair;
//using std::pair;

namespace {
// A UDIM set's tiles as a frame sequence in the tile number, so that they are stamped as one, or
// empty for a path naming no UDIM set.
std::string
udimSequencePattern(const std::string& path)
{
    static const std::string token("<UDIM>");
    const std::size_t at = path.find(token);

    if (at == std::string::npos) {
        return std::string();
    }

    return path.substr(0, at) + "%04d" + path.substr(at + token.size());
}

void
expandProjectPath(KnobHolder* holder,
                  std::string& path)
{
    if (path.empty() || !holder || !holder->getApp()) {
        return;
    }
    holder->getApp()->getProject()->canonicalizePath(path);
}

void
expandProjectPathFor(const KnobI* reader,
                     KnobHolder* holder,
                     std::string& path,
                     double time,
                     ViewIdx view)
{
    if (path.empty() || !holder || !holder->getApp()) {
        return;
    }
    holder->getApp()->getProject()->canonicalizePath(reader, path, time, view);
}

// Every name text spells as [name] that a project variable could have.
void
appendSpelledVariables(const std::string& text,
                       std::set<std::string>* names)
{
    std::size_t open = text.find('[');
    while (open != std::string::npos) {
        const std::size_t close = text.find_first_of("[]", open + 1);
        if (close == std::string::npos) {
            return;
        }
        if (text[close] == ']') {
            const std::string name = text.substr(open + 1, close - open - 1);
            if (RFV::isValidVariableName(name) && !Project::isBuiltinPathVariableName(name)) {
                names->insert(name);
            }
            open = text.find('[', close + 1);
        } else {
            open = close;
        }
    }
}

bool
spellsVariable(const std::vector<std::string>& texts)
{
    std::set<std::string> names;
    for (const std::string& text : texts) {
        appendSpelledVariables(text, &names);
        if (!names.empty()) {
            return true;
        }
    }

    return false;
}

// What a file knob's paths read of the render context: each variable they spell, through the
// values of the project variables they spell too, since expansion substitutes those as well (see
// Project::canonicalizePath()). Recomputed on every ask, which the node's read-set memoizes.
class PathVariableReadSource
    : public ContextReadSource {
public:
    typedef std::function<void(std::vector<std::string>*)> TextsGetter;

    PathVariableReadSource(const KnobHelper* knob,
                           const TextsGetter& texts)
        : _knob(knob)
        , _texts(texts)
    {
    }

    virtual void appendContextReads(RenderContextReadSet* reads) const OVERRIDE FINAL
    {
        std::vector<std::string> texts;
        _texts(&texts);
        std::set<std::string> names;
        for (const std::string& text : texts) {
            appendSpelledVariables(text, &names);
        }
        if (names.empty()) {
            return;
        }
        KnobHolderPtr pin;
        KnobHolder* holder = _knob->pinHolder(&pin);
        const AppInstancePtr app = holder ? holder->getApp() : AppInstancePtr();
        const ProjectPtr project = app ? app->getProject() : ProjectPtr();
        if (project) {
            std::map<std::string, std::string> env;
            project->getEnvironmentVariables(env);
            std::vector<std::string> pending(names.begin(), names.end());
            while (!pending.empty()) {
                const std::string name = pending.back();
                pending.pop_back();
                std::map<std::string, std::string>::const_iterator found = env.find(name);
                if (found == env.end()) {
                    continue;
                }
                std::set<std::string> spelled;
                appendSpelledVariables(found->second, &spelled);
                for (const std::string& other : spelled) {
                    if (names.insert(other).second) {
                        pending.push_back(other);
                    }
                }
            }
        }
        RenderContextReadSet own;
        for (const std::string& name : names) {
            own.add(RenderContextName::plain(name));
            own.add(RenderContextName::choiceLabels(name));
        }
        if (project) {
            RFV::appendProjectVariableReads(*project, &own);
        }
        reads->merge(own);
    }

private:
    const KnobHelper* const _knob;
    const TextsGetter _texts;
};
} // anon namespace

/***********************************KnobFile*****************************************/

KnobFile::KnobFile(KnobHolder* holder,
                   const std::string& description,
                   int dimension,
                   bool declaredByPlugin)
    : AnimatingKnobStringHelper(holder, description, dimension, declaredByPlugin)
    , _isInputImage(false)
    , _opensSequences(false)
    , _reloadButton()
    , _contextStampsMutex()
    , _contextStampsGeneration(0)
    , _contextStamps()
    , _contextPaths()
{
    addContextReadSource(std::make_shared<PathVariableReadSource>(this, [this](std::vector<std::string>* texts) {
        getPathTexts(texts);
    }));
}

KnobFile::~KnobFile()
{
}

KnobButtonPtr
KnobFile::createReloadButton(const std::string& scriptName,
                             const QString& hint)
{
    KnobButtonPtr button = AppManager::createKnob<KnobButton>(getHolder(), tr("Reload").toStdString());

    button->setName(scriptName);
    button->setHintToolTip(hint);
    setAddNewLine(false);
    _reloadButton = button;

    return button;
}

void
KnobFile::reloadFile()
{
    FileStampRegistry::instance().noteReload(getResolvedPath());
    invalidateFileStamp();
    assert( getHolder() );
    EffectInstance* effect = dynamic_cast<EffectInstance*>(getHolder());
    if (effect) {
        effect->purgeCaches();
        // The file may have changed in a way its stamp misses, which leaves the hash as it was.
        effect->clearActionsCache();
        effect->clearPersistentMessage(false);
    }
    reloadOtherNodesReadingTheseFiles();
    evaluateValueChange(0, getCurrentTime(), ViewIdx(0), eValueChangedReasonNatronInternalEdited);
}

void
KnobFile::reloadOtherNodesReadingTheseFiles()
{
    const std::string path = getResolvedPath();
    EffectInstance* effect = dynamic_cast<EffectInstance*>(getHolder());

    if (path.empty() || !effect) {
        return;
    }
    reloadNodesReadingFiles(std::vector<std::string>(1, path), effect);
}

void
KnobFile::reloadNodesReadingFiles(const std::vector<std::string>& paths,
                                  const EffectInstance* reloader)
{
    if (paths.empty() || !appPTR) {
        return;
    }
    // The stamps are shared per path by every project in the process, so every other node reading
    // these files, in any of them, must re-key too, and drop the frame listing, headers and
    // metadata it read from them: otherwise its next stamp read takes the reloaded file's identity
    // while its stored hash still names the old one.
    const AppInstanceVec apps = appPTR->getAppInstances();
    for (AppInstanceVec::const_iterator app = apps.begin(); app != apps.end(); ++app) {
        if (!*app || !(*app)->getProject() || (*app)->getProject()->isProjectClosing()) {
            continue;
        }
        NodesList nodes;
        (*app)->getProject()->getNodes_recursive(nodes, false);
        for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
            EffectInstancePtr other = (*it)->getEffectInstance();
            if (!other || other.get() == reloader) {
                continue;
            }
            const KnobsVec& knobs = other->getKnobs();
            bool affected = false;
            for (KnobsVec::const_iterator k = knobs.begin(); k != knobs.end(); ++k) {
                KnobFile* otherFile = dynamic_cast<KnobFile*>(k->get());
                if (!otherFile) {
                    continue;
                }
                const std::string otherPath = otherFile->getResolvedPath();
                for (std::size_t i = 0; i < paths.size(); ++i) {
                    if (FileStampRegistry::coversSameFiles(paths[i], otherPath)) {
                        otherFile->invalidateFileStamp();
                        affected = true;
                        break;
                    }
                }
            }
            if (affected) {
                other->purgeCaches();
                other->clearActionsCache();
                other->clearPersistentMessage(false);
                // The file stamps were just dropped, so the stored hashes predate them.
                (*it)->markHashDirty();
                // The format and the rest of the metadata still describe the file as it was read
                // before, and nodes below clip to that format.
                other->dropCachedMetadataDownstream();
                other->refreshMetadataSideEffects();
                other->onFilesReloaded();
            } else if (other->refreshFileDependencies(paths)) {
                (*it)->markHashDirty();
            }
        }
    }
} // KnobFile::reloadNodesReadingFiles

bool
KnobFile::refreshStaleStamp()
{
    if (!qApp || (QThread::currentThread() != qApp->thread())) {
        return false;
    }
    EffectInstance* effect = dynamic_cast<EffectInstance*>(getHolder());
    if (effect && effect->getApp()) {
        const AppInstancePtr app = effect->getApp();
        if (app->isReplayingUndo() || (app->getProject() && app->getProject()->isLoadingProject())) {
            return false;
        }
    }
    const std::string path = getResolvedPath();
    if (path.empty() || !FileStampRegistry::instance().isRecordedAndStale(path)) {
        return false;
    }
    // A reload waits for the renders reading the file, and those may need the Python lock.
    PythonUnlockedWhileWaiting unlocked;
    const KnobButtonPtr button = getReloadButton();
    if (button) {
        button->trigger();
    } else {
        reloadFile();
    }

    return true;
}

bool
KnobFile::refreshStaleStampOnNewPath(const std::string& previousResolvedPath)
{
    if (getResolvedPath() == previousResolvedPath) {
        return false;
    }

    return refreshStaleStamp();
}

void
KnobFile::refreshStaleStampsOfNodes(const NodesList& nodes)
{
    NodesList all;
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if (!*it) {
            continue;
        }
        all.push_back(*it);
        NodeGroup* group = (*it)->isEffectGroup();
        if (group) {
            group->getNodes_recursive(all, false);
        }
    }
    for (NodesList::const_iterator it = all.begin(); it != all.end(); ++it) {
        EffectInstancePtr effect = (*it)->getEffectInstance();
        if (!effect) {
            continue;
        }
        const KnobsVec knobs = effect->getKnobs();
        for (KnobsVec::const_iterator k = knobs.begin(); k != knobs.end(); ++k) {
            KnobFile* file = dynamic_cast<KnobFile*>(k->get());
            if (file) {
                file->refreshStaleStamp();
            }
        }
    }
}

void
KnobFile::appendPathsReadByOtherProjects(const Project* except,
                                         std::vector<std::string>* paths)
{
    if (!appPTR) {
        return;
    }
    const AppInstanceVec apps = appPTR->getAppInstances();
    for (AppInstanceVec::const_iterator app = apps.begin(); app != apps.end(); ++app) {
        const ProjectPtr project = *app ? (*app)->getProject() : ProjectPtr();
        if (!project || (project.get() == except) || project->isProjectClosing()) {
            continue;
        }
        NodesList nodes;
        project->getNodes_recursive(nodes, false);
        for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
            EffectInstancePtr effect = (*it)->getEffectInstance();
            if (!effect) {
                continue;
            }
            const KnobsVec& knobs = effect->getKnobs();
            for (KnobsVec::const_iterator k = knobs.begin(); k != knobs.end(); ++k) {
                if (KnobFile* file = dynamic_cast<KnobFile*>(k->get())) {
                    const std::string path = file->getResolvedPath();
                    if (!path.empty()) {
                        paths->push_back(path);
                    }
                    QMutexLocker l(&file->_contextStampsMutex);
                    paths->insert(paths->end(), file->_contextPaths.begin(), file->_contextPaths.end());
                } else if (KnobOutputFile* output = dynamic_cast<KnobOutputFile*>(k->get())) {
                    // A Write reading its files back stamps its output pattern.
                    const std::string pattern = output->getResolvedPattern();
                    if (!pattern.empty()) {
                        paths->push_back(pattern);
                    }
                }
            }
        }
    }
} // KnobFile::appendPathsReadByOtherProjects

bool
KnobFile::canAnimate() const
{
    return true;
}

std::string
KnobFile::getResolvedPath()
{
    std::string path = getValue();
    KnobHolderPtr pin;

    expandProjectPath(pinHolder(&pin), path);

    return path;
}

std::string
KnobFile::getSingleFilePath()
{
    const std::string path = getResolvedPath();

    if (FileStampRegistry::hasFramePattern(path)) {
        return std::string();
    }

    return path;
}

void
KnobFile::invalidateFileStamp()
{
    const std::string path = getResolvedPath();

    if (!path.empty()) {
        FileStampRegistry::instance().invalidate(path);
        const std::string tiles = udimSequencePattern(path);
        if (!tiles.empty()) {
            FileStampRegistry::instance().invalidate(tiles);
        }
    }
    std::set<std::string> contextPaths;
    {
        QMutexLocker l(&_contextStampsMutex);
        contextPaths.swap(_contextPaths);
        _contextStamps.clear();
    }
    for (const std::string& contextPath : contextPaths) {
        FileStampRegistry::instance().invalidate(contextPath);
    }
    invalidateContentHash();
}

void
KnobFile::getPathTexts(std::vector<std::string>* texts) const
{
    texts->push_back(getRawValue(0));
    std::map<int, std::string> keyframes;
    getAnimation().save(&keyframes);
    for (std::map<int, std::string>::const_iterator it = keyframes.begin(); it != keyframes.end(); ++it) {
        texts->push_back(it->second);
    }
}

bool
KnobFile::spellsPathVariables() const
{
    std::vector<std::string> texts;
    getPathTexts(&texts);

    return spellsVariable(texts);
}

void
KnobFile::appendContextFileStamps(const RenderContextPtr& context,
                                  std::map<std::string, U64>* stamps)
{
    if (!context || context->isEmpty()) {
        return;
    }
    const U64 generation = getRenderContextReadsGeneration();
    const U64 contextHash = context->hash();
    std::vector<std::pair<std::string, U64>> result;
    bool cached = false;
    {
        QMutexLocker l(&_contextStampsMutex);
        if (_contextStampsGeneration != generation) {
            _contextStampsGeneration = generation;
            _contextStamps.clear();
        }
        std::map<U64, std::vector<std::pair<std::string, U64>>>::const_iterator found = _contextStamps.find(contextHash);
        if (found != _contextStamps.end()) {
            result = found->second;
            cached = true;
        }
    }

    if (!cached) {
        KnobHolderPtr pin;
        KnobHolder* holder = pinHolder(&pin);
        const AppInstancePtr app = holder ? holder->getApp() : AppInstancePtr();
        const ProjectPtr project = app ? app->getProject() : ProjectPtr();
        const std::pair<std::string, U64> unknown(std::string(), FileStampRegistry::sessionStamp());
        if (project && (!getExpression(0).empty() || getMaster(0).second)) {
            // The value at the frames a render reads cannot be listed without evaluating it there.
            result.push_back(unknown);
        } else if (project && spellsPathVariables()) {
            // A step-interpolated value only ever takes its keyframes' values, so stamping each
            // keys every frame without knowing which one the render reads.
            std::map<int, std::string> keyframes;
            getAnimation().save(&keyframes);
            std::vector<std::string> texts;
            if (keyframes.empty()) {
                texts.push_back(getValue());
            } else {
                for (std::map<int, std::string>::const_iterator it = keyframes.begin(); it != keyframes.end(); ++it) {
                    texts.push_back(it->second);
                }
            }
            FileStampRegistry& registry = FileStampRegistry::instance();
            std::set<std::string> seen;
            bool unknownAdded = false;
            for (const std::string& text : texts) {
                if (text.empty() || !seen.insert(text).second) {
                    continue;
                }
                std::string expanded = text;
                if (!project->canonicalizePathUnder(context, expanded)) {
                    if (!unknownAdded) {
                        result.push_back(unknown);
                        unknownAdded = true;
                    }
                    continue;
                }
                std::string base = text;
                project->canonicalizePath(base);
                if (expanded == base) {
                    continue;
                }
                result.push_back(std::make_pair(expanded, FileStampRegistry::hasFramePattern(expanded) ? registry.sequenceStamp(expanded) : registry.stamp(expanded)));
            }
        }

        QMutexLocker l(&_contextStampsMutex);
        if (_contextStampsGeneration == generation) {
            // Each context a render under Set nodes keys the node under adds one.
            if (_contextStamps.size() >= 64) {
                _contextStamps.clear();
            }
            _contextStamps[contextHash] = result;
        }
        for (const std::pair<std::string, U64>& entry : result) {
            if (!entry.first.empty()) {
                _contextPaths.insert(entry.first);
            }
        }
    }

    for (const std::pair<std::string, U64>& entry : result) {
        (*stamps)[entry.first] = entry.second;
    }
} // KnobFile::appendContextFileStamps

void
KnobFile::appendUnmemoizedContentHash(ContentHasher& h) const
{
    // getValue() is not const; it only reads the stored value.
    const std::string path = const_cast<KnobFile*>(this)->getResolvedPath();
    FileStampRegistry& registry = FileStampRegistry::instance();

    const std::string tiles = udimSequencePattern(path);
    if (path.empty()) {
        h.appendI64(0);
    } else if (!tiles.empty()) {
        h.appendI64(3);
        h.appendU64(registry.sequenceStamp(tiles));
    } else if (FileStampRegistry::hasFramePattern(path)) {
        h.appendI64(2);
        h.appendU64(registry.sequenceStamp(path));
    } else {
        h.appendI64(1);
        h.appendU64(registry.stamp(path));
    }
    // A reload must render again even when the stamps are unchanged, as the renderers then drop
    // the textures they hold for the path. An input image is decoded by Natron against its stamps,
    // so reloading it unchanged keeps its hash and its cached images.
    const std::uint64_t reloads = (path.empty() || _isInputImage) ? 0 : registry.reloadGeneration(path);
    if (reloads > 0) {
        h.appendU64(reloads);
    }
}

const std::string KnobFile::_typeNameStr("InputFile");
const std::string &
KnobFile::typeNameStatic()
{
    return _typeNameStr;
}

const std::string &
KnobFile::typeName() const
{
    return typeNameStatic();
}

std::string
KnobFile::getFileName(int time,
                      ViewSpec view)
{
    KnobHolderPtr pin;
    KnobHolder* holder = pinHolder(&pin);

    const ViewIdx readView = view.isViewIdx() ? ViewIdx(view.value()) : ViewIdx(0);

    if (!_isInputImage) {
        std::string path = getValue(0, view);
        expandProjectPathFor(this, holder, path, time, readView);

        return path;
    } else {
        ///try to interpret the pattern and generate a filename if indexes are found
        std::vector<std::string> views;
        if (holder && holder->getApp()) {
            views = holder->getApp()->getProject()->getProjectViewNames();
        }
        if ( !view.isViewIdx() ) {
            view = ViewIdx(0);
        }

        std::string pattern = getValue(0, ViewIdx(0));
        expandProjectPathFor(this, holder, pattern, time, readView);

        return SequenceParsing::generateFileNameFromPattern(pattern, views, time, view);
    }
}

std::string
KnobFile::getResolvedPathAt(double time,
                            ViewIdx view)
{
    std::string path = getValue();
    KnobHolderPtr pin;

    expandProjectPathFor(this, pinHolder(&pin), path, time, view);

    return path;
}

/***********************************KnobOutputFile*****************************************/

KnobOutputFile::KnobOutputFile(KnobHolder* holder,
                               const std::string& description,
                               int dimension,
                               bool declaredByPlugin)
    : KnobStringBase(holder, description, dimension, declaredByPlugin)
    , _isOutputImage(false)
    , _sequenceDialog(true)
    , _showsRewriteButton(true)
    , _fileExtensions()
{
    addContextReadSource(std::make_shared<PathVariableReadSource>(this, [this](std::vector<std::string>* texts) {
        texts->push_back(getRawValue(0));
    }));
}


void
KnobOutputFile::rewriteFile()
{
    assert( getHolder() );
    EffectInstance* effect = dynamic_cast<EffectInstance*>(getHolder());
    if (effect) {
        effect->purgeCaches();
        effect->clearPersistentMessage(false);
    }
    evaluateValueChange(0, getCurrentTime(), ViewIdx(0), eValueChangedReasonNatronInternalEdited);
}

bool
KnobOutputFile::canAnimate() const
{
    return false;
}

const std::string KnobOutputFile::_typeNameStr("OutputFile");
const std::string &
KnobOutputFile::typeNameStatic()
{
    return _typeNameStr;
}

const std::string &
KnobOutputFile::typeName() const
{
    return typeNameStatic();
}

QString
KnobOutputFile::generateFileNameAtTime(SequenceTime time,
                                       ViewSpec view)
{
    std::vector<std::string> views;
    KnobHolderPtr pin;
    KnobHolder* holder = pinHolder(&pin);

    if (holder && holder->getApp()) {
        views = holder->getApp()->getProject()->getProjectViewNames();
    }
    if ( !view.isViewIdx() ) {
        view = ViewIdx(0);
    }

    std::string pattern = getValue(0, ViewIdx(0));
    expandProjectPath(holder, pattern);

    return QString::fromUtf8(SequenceParsing::generateFileNameFromPattern(pattern, views, time, view).c_str());
}

std::string
KnobOutputFile::getResolvedPattern()
{
    std::string pattern = getValue(0, ViewIdx(0));
    KnobHolderPtr pin;

    expandProjectPath(pinHolder(&pin), pattern);

    return pattern;
}

/***********************************KnobPath*****************************************/

KnobPath::KnobPath(KnobHolder* holder,
                   const std::string &description,
                   int dimension,
                   bool declaredByPlugin)
    : KnobTable(holder, description, dimension, declaredByPlugin)
    , _isMultiPath(false)
    , _isStringList(false)
{
    addContextReadSource(std::make_shared<PathVariableReadSource>(this, [this](std::vector<std::string>* texts) {
        texts->push_back(getRawValue(0));
    }));
}

const std::string KnobPath::_typeNameStr("Path");
const std::string &
KnobPath::typeNameStatic()
{
    return _typeNameStr;
}

const std::string &
KnobPath::typeName() const
{
    return typeNameStatic();
}

void
KnobPath::setMultiPath(bool b)
{
    _isMultiPath = b;
}

bool
KnobPath::isMultiPath() const
{
    return _isMultiPath;
}

void
KnobPath::setAsStringList(bool b)
{
    setMultiPath(b);
    _isStringList = b;
}

bool
KnobPath::getIsStringList() const
{
    return _isStringList;
}

std::string
KnobPath::generateUniquePathID(const std::list<std::vector<std::string> >& paths)
{
    std::string baseName("Path");
    int idx = 0;
    bool found;
    std::string name;

    do {
        std::stringstream ss;
        ss << baseName;
        ss << idx;
        name = ss.str();
        found = false;
        for (std::list<std::vector<std::string> >::const_iterator it = paths.begin(); it != paths.end(); ++it) {
            if ( (*it)[0] == name ) {
                found = true;
                break;
            }
        }
        ++idx;
    } while (found);

    return name;
}

bool
KnobPath::isCellEnabled(int /*row*/,
                        int /*col*/,
                        const QStringList& values) const
{
    if ( ( values[0] == QString::fromUtf8(NATRON_PROJECT_ENV_VAR_NAME) ) ||
         ( values[0] == QString::fromUtf8(NATRON_OCIO_ENV_VAR_NAME) ) ) {
        return false;
    }

    return true;
}

bool
KnobPath::isCellBracketDecorated(int /*row*/,
                                 int col) const
{
    if ( (col == 0) && _isMultiPath && !_isStringList ) {
        return true;
    }

    return false;
}

void
KnobPath::getPaths(std::list<std::string>* paths)
{
    std::list<std::vector<std::string> > table;

    getTable(&table);
    for (std::list<std::vector<std::string> >::iterator it = table.begin(); it != table.end(); ++it) {
        assert(it->size() == 2);
        paths->push_back( (*it)[1] );
    }
}

void
KnobPath::prependPath(const std::string& path)
{
    if (!_isMultiPath) {
        setValue(path);
    } else {
        std::list<std::vector<std::string> > paths;
        getTable(&paths);
        std::string name = generateUniquePathID(paths);
        std::vector<std::string> row(2);
        row[0] = name;
        row[1] = path;
        paths.push_front(row);
        setTable(paths);
    }
}

void
KnobPath::appendPath(const std::string& path)
{
    if (!_isMultiPath) {
        setValue(path);
    } else {
        std::list<std::vector<std::string> > paths;
        getTable(&paths);
        for (std::list<std::vector<std::string> >::iterator it = paths.begin(); it != paths.end(); ++it) {
            if ( (*it)[1] == path ) {
                return;
            }
        }
        std::string name = generateUniquePathID(paths);
        std::vector<std::string> row(2);
        row[0] = name;
        row[1] = path;
        paths.push_back(row);
        setTable(paths);
    }
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_KnobFile.cpp"
