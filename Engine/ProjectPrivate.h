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

#ifndef PROJECTPRIVATE_H
#define PROJECTPRIVATE_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QCoreApplication>
#include <QDateTime>
#include <QFuture>
#include <QFutureWatcher>
#include <QMutex>
#include <QString>
#include <QWaitCondition>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/EngineFwd.h"
#include "Engine/Format.h"
#include "Engine/GenericSchedulerThreadWatcher.h"
#include "Engine/GraphEditRecorder.h"
#include "Engine/KnobFactory.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/LayerRegistry.h"
#include "Engine/Project.h"
#include "Engine/TLSHolder.h"

#include "Serialization/ProjectSerialization.h"
#include "Serialization/SerializationFwd.h"

NATRON_NAMESPACE_ENTER

struct ProjectPrivate
{
    Q_DECLARE_TR_FUNCTIONS(Project)

public:
    Project* _publicInterface;
    mutable QMutex projectLock; //< protects the whole project
    QString lastAutoSaveFilePath; //< absolute file path of the last auto-save file
    // Moves before every auto-save is written, so a save finishing later on another thread can
    // tell whether the auto-save it would remove is still the one made before it.
    struct AutoSaveSerial {
        std::mutex mutex;
        U64 value = 0;
    };
    std::shared_ptr<AutoSaveSerial> autoSaveSerial = std::make_shared<AutoSaveSerial>();
    std::shared_ptr<PendingCatalogueSave> pendingCatalogueSave; //< of the last user save; under projectLock
    bool hasProjectBeenSavedByUser; //< has this project ever been saved by the user?
    bool loadedFromFolder; //< opened from an unzipped bundle folder and not saved since
    QString catalogueWorkFolder; //< where the render catalogue keeps what the project file does not hold yet
    QString recoveredCatalogueFolder; //< the catalogue work folder named by the auto-save the project was restored from
    Project::LiveSessionRole liveSessionRole = Project::LiveSessionRole::eNone;
    QString liveSessionTitle;
    QDateTime ageSinceLastSave; //< the last time the user saved
    QDateTime lastAutoSave; //< the last time since autosave
    // Milliseconds since the epoch. Kept as a number because converting a local QDateTime reads
    // the time zone database on every call, and every node hash recompute reads this.
    std::atomic<qint64> projectCreationTime;
    std::list<Format> builtinFormats;
    std::list<Format> additionalFormats; //< added by the user
    int automaticFormat = -1; //< index in additionalFormats of the one setProjectFormat() added, or -1; under formatMutex
    std::atomic<U64> formatsGeneration { 0 }; //< moves whenever builtinFormats or additionalFormats change
    mutable QRecursiveMutex formatMutex;

    // The project-level source of truth for layers; a unique_ptr (not a value member)
    // because it is swapped wholesale on Project::reset(), and LayerRegistry holds a
    // QMutex and is therefore non-copyable/non-assignable.
    std::unique_ptr<LayerRegistry> layers;

    std::unique_ptr<GraphEditRecorder> graphEditRecorder;

    ///Project parameters (settings)
    KnobPathPtr envVars;
    std::map<std::string, std::string> builtinPathValues; //< envVars' built-in rows when it last changed
    KnobStringPtr projectName; //< name of the project, e.g: "Untitled.ntpz"
    KnobStringPtr projectPath;  //< path of the project, e.g: /Users/Lala/Projects/
    KnobChoicePtr formatKnob; //< built from builtinFormats & additionalFormats
    KnobButtonPtr addFormatKnob;
    KnobPathPtr viewsList;
    KnobLayersPtr defaultLayersList;
    KnobButtonPtr setupForStereoButton;
    KnobBoolPtr previewMode; //< auto or manual
    KnobChoicePtr ocioConfig;
    KnobFilePtr ocioConfigFile;
    KnobChoicePtr workingSpace;
    KnobChoicePtr colorSpace8Bit;
    KnobChoicePtr colorSpace16Bit;
    KnobChoicePtr colorSpaceLog;
    KnobChoicePtr colorSpaceFloat;
    KnobChoicePtr viewerDisplay;
    KnobChoicePtr viewerView;
    KnobChoicePtr viewerProcess;
    ProjectColorManagementPtr colorManagement;
    bool suppressColorManagementRefresh; // main thread only
    int autoSaveSuppressions = 0; //< see Project::AutoSaveSuppressor; main thread only
    U64 loadedOCIOConfigStamp = 0; //< stamp of the config file last loaded, 0 for a built-in one; main thread only
    mutable QMutex ocioConfigErrorMutex;
    std::string ocioConfigError; // non-empty while the OCIO override cannot be loaded
    KnobDoublePtr frameRate;
    KnobChoicePtr upAxis;
    KnobDoublePtr metersPerUnit;
    KnobStringPtr materialsScope;
    KnobIntPtr frameRange;
    KnobBoolPtr lockFrameRange;
    KnobBoolPtr frameRangeEdited;
    KnobBoolPtr formatEdited;
    KnobStringPtr natronVersion;
    KnobStringPtr originalAuthorName, lastAuthorName;
    KnobStringPtr projectCreationDate;
    KnobStringPtr saveDate;
    KnobStringPtr onProjectLoadCB;
    KnobStringPtr onProjectSaveCB;
    KnobStringPtr onProjectCloseCB;
    KnobStringPtr onNodeCreated;
    KnobStringPtr onNodeDeleted;
    KnobGroupPtr rfvGroup;
    // The knobs of the variables page that expand as [name] in file paths, by name, for render
    // threads. Retaken on the main thread whenever the user knobs change.
    std::shared_ptr<const std::map<std::string, KnobIPtr>> pathVariables;
    mutable QMutex pathVariablesMutex;
    std::list<std::string> builtInPagesOrder; //< the project's own pages, the variables page included, in creation order
    TimeLinePtr timeline; // global timeline
    bool autoSetProjectFormat;
    bool layersKnobRefreshQueued; // main thread only
    mutable QMutex serializationFilterMutex;
    std::function<void(Serialization::ProjectSerialization*)> serializationFilter;
    mutable QMutex isLoadingProjectMutex;
    bool isLoadingProject; //< true when the project is loading
    bool isLoadingProjectInternal; //< true when loading the internal project (not gui)
    std::string projectId;
    mutable QMutex isSavingProjectMutex;
    bool isSavingProject; //< true when the project is saving
    QThread* savingThread; //< the thread running the save while isSavingProject
    QWaitCondition savingFinishedCond; //< woken when isSavingProject goes back to false
    int savesWaiting; //< saves waiting for the running one, see Project::saveProject_imp
    int mainThreadSaves; //< main-thread saveProject_imp calls waiting or saving, main thread only
    U64 saveGeneration = 0; //< see Project::getSaveGeneration, under isSavingProjectMutex
    std::shared_ptr<QTimer> autoSaveTimer;
    std::list<std::shared_ptr<QFutureWatcher<void> > > autoSaveFutures;
    mutable QMutex projectClosingMutex;
    bool projectClosing;
    std::shared_ptr<TLSHolder<Project::ProjectTLSData> > tlsData;

    mutable QMutex loadWarningsMutex;
    QStringList loadWarnings; //< problems the last load worked around, see Project::addLoadWarning()

    mutable QMutex nodesByIdMutex;
    std::unordered_map<std::string, NodeWPtr> nodesById; //< see Project::findNodeById()
    // Keyed by originKey(), see Project::findActiveNodeWithOrigin().
    std::unordered_multimap<std::string, NodeWPtr> nodesByOrigin; //< guarded by nodesByIdMutex

    // Written on the main thread only; the auto-save reads them from its own thread.
    mutable QMutex mergeStateMutex;
    std::list<Serialization::TemplateImportSerialization> templateImports; //< guarded by mergeStateMutex
    std::vector<Serialization::MergeConflict> mergeConflicts; //< guarded by mergeStateMutex

    static std::string originKey(const std::string& templateKey, const std::string& templateNodeId);
    static void eraseOrigin(std::unordered_multimap<std::string, NodeWPtr>* index, const std::string& key, const Node* node);

    // The layers table's "Used by" counts, with each counted node's share, so a node's change is
    // counted without walking every node. A counted group has an entry even with no layer of its
    // own: whether it is counted decides whether the nodes inside it are.
    struct LayerUser {
        NodeWPtr node;
        std::set<std::string> ids;
        bool isGroup = false;
    };
    mutable QMutex layerUsersMutex;
    mutable bool layerUsersValid = false; //< false: rebuilt by a walk on the next read
    mutable std::unordered_map<const Node*, LayerUser> layerUsersByNode;
    mutable std::map<std::string, int> layerUsersCount;

    // Project::getContentDigest() without the OCIO file stamp, and the state it was computed from.
    mutable QMutex contentDigestMutex; //< protects the contentDigest* fields
    mutable bool contentDigestValid = false;
    mutable U64 contentDigestKnobsGeneration = 0;
    mutable U64 contentDigestFormatsGeneration = 0;
    mutable std::shared_ptr<const std::vector<LayerRegistryEntry>> contentDigestLayers;
    mutable std::string contentDigestOCIOSource;
    mutable U64 contentDigestRenderSettings = 0;
    mutable U64 contentDigest = 0; //< carries its salt flag

    // only used on the main-thread
    struct RenderWatcher
    {
        NodeRenderWatcherPtr watcher;
        AfterQuitProcessingI* receiver;
    };

    std::list<RenderWatcher> renderWatchers;

    ProjectPrivate(Project* project);

    /**
     * @brief Tells the app which Natron build saved serialization, when the file says. A
     * partially read serialization is enough: its header is read first.
     **/
    void setProjectBeingLoadedInfo(const Serialization::ProjectSerialization& serialization) const;

    bool restoreFromSerialization(const Serialization::ProjectSerialization& serialization, const QString& name, const QString& path, bool* mustSave);

    bool restoreFromSerializedData(qint64 creationDate,
                                   const std::list<Format>& serializedAdditionalFormats,
                                   int serializedAutomaticFormat,
                                   const std::list<LayerRegistryEntry>& serializedLayers,
                                   const std::list<Serialization::KnobSerialization>& projectSerializedValues,
                                   const std::list<Serialization::GroupKnobSerialization>& userPages,
                                   const std::list<std::string>& pagesOrder,
                                   SequenceTime currentTime,
                                   const std::list<Serialization::NodeSerializationPtr>& serializedNodes,
                                   const QString& name,
                                   const QString& path,
                                   bool* mustSave);

    /**
     * @brief Creates the saved user pages with their groups and knobs and their values, then
     * applies pagesOrder, or implicitPagesOrder() when it is empty. The saved variables page and
     * its RFV group refill the project's own; any other page, group or knob whose name a project
     * knob already has is dropped with a load warning.
     * @returns userPages without what was dropped.
     **/
    std::list<Serialization::GroupKnobSerialization> restoreUserPages(const std::list<Serialization::GroupKnobSerialization>& userPages,
                                                                      const std::list<std::string>& pagesOrder);

    /**
     * @brief Restores the expressions and links saved with the knobs of the user pages. Called once
     * every node exists, before KnobHelper::restoreLinkGroups(). A link whose target is missing is
     * left out with a load warning.
     **/
    void restoreUserPageLinksAndExpressions(const std::list<Serialization::GroupKnobSerialization>& userPages,
                                            const NodesList& allNodes);

    /**
     * @brief Deletes every user knob of the project but the variables page and its group.
     **/
    void clearUserKnobs();

    /**
     * @brief The page order a save leaves out: the built-in pages in creation order, then the
     * pages of userPages that are not built-in, in their order there.
     **/
    std::list<std::string> implicitPagesOrder(const std::list<Serialization::GroupKnobSerialization>& userPages) const;

    bool findFormat(int index, Format* format) const;
    bool findFormat(const std::string& formatSpec, Format* format) const;
    /**
     * @brief Auto fills the project directory parameter given the project file path
     **/
    void autoSetProjectDirectory(const QString& path);

    std::string runOnProjectSaveCallback(const std::string& filename, bool autoSave);

    void runOnProjectCloseCallback();

    void runOnProjectLoadCallback();

    void setProjectFilename(const std::string& filename);
    std::string getProjectFilename() const;

    void setProjectPath(const std::string& path);
    std::string getProjectPath() const;
    static QString generateStringFromFormat(const Format & f)
    {
        QString formatStr;

        if (!f.getName().empty()) {
            formatStr.append( QString::fromUtf8( f.getName().c_str() ) );
            formatStr.append( QLatin1Char(' ') );
        }
        formatStr.append( QString::number( f.width() ) );
        formatStr.append( QLatin1Char('x') );
        formatStr.append( QString::number( f.height() ) );
        double par = f.getPixelAspectRatio();
        if (par != 1.) {
            formatStr.append( QLatin1Char(' ') );
            formatStr.append( QString::number( f.getPixelAspectRatio(), 'f', 2 ) );
        }

        return formatStr;
    }

    static bool generateFormatFromString(const QString& spec,
                                         Format* f)
    {
        QString str = spec.trimmed();

        // Some old specs were like this: ' 960 x 540 1" meaning we have to remove spaces before 'x' and after
        int foundX = str.lastIndexOf( QLatin1Char('x') );

        if (foundX == -1) {
            return false;
        }

        QString widthStr, heightStr, formatName, parStr;
        int i = foundX - 1;

        // Iterate backward to get width string, then forward
        // ignore initial spaces
        while ( i >= 0 && str[i] == QLatin1Char(' ') ) {
            --i;
        }

        while ( i >= 0 && str[i] != QLatin1Char(' ') ) {
            widthStr.push_front(str[i]);
            --i;
        }

        while ( i >= 0 && str[i] == QLatin1Char(' ') ) {
            --i;
        }

        while ( i >= 0 && str[i] != QLatin1Char(' ') ) {
            formatName.push_front(str[i]);
            --i;
        }

        i = foundX + 1;
        while ( i < str.size() && str[i] == QLatin1Char(' ') ) {
            ++i;
        }

        while ( i < str.size() && str[i] != QLatin1Char(' ') ) {
            heightStr.push_back(str[i]);
            ++i;
        }

        while ( i < str.size() && str[i] == QLatin1Char(' ') ) {
            ++i;
        }

        while ( i < str.size() && str[i] != QLatin1Char(' ') ) {
            parStr.push_back(str[i]);
            ++i;
        }


        f->setName( formatName.toStdString() );
        f->x1 = 0;
        f->y1 = 0;
        f->x2 = widthStr.toInt();
        f->y2 = heightStr.toInt();

        if ( !parStr.isEmpty() ) {
            f->setPixelAspectRatio( parStr.toDouble() );
        }

        return true;
    } // generateFormatFromString
};

NATRON_NAMESPACE_EXIT

#endif // PROJECTPRIVATE_H
