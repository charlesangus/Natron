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

#ifndef Engine_Nodes_Scene_USDVolume_h
#define Engine_Nodes_Scene_USDVolume_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/FileStampRegistry.h"
#include "Engine/Nodes/IO/ReadTimeDomainKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/VolumeFields.h"
#include "Serialization/SerializationFwd.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDVOLUME "USDVolume"

#define kUSDVolumeParamFile "file"
#define kUSDVolumeParamReload "reload"
#define kUSDVolumeParamGrids "grids"
#define kUSDVolumeParamGridList "gridList"
#define kUSDVolumeParamPivot "pivot"

// A grid row's knobs are named <row name> followed by these.
#define kUSDVolumeGridToggleSuffix "Grid"
#define kUSDVolumeGridFieldNameSuffix "FieldName"

NATRON_NAMESPACE_ENTER

struct SceneLayerEdit;

/**
 * @brief Authors a UsdVolVolume reading an OpenVDB file or frame sequence, with one OpenVDBAsset
 * per grid of the file: the volume's field:<Field Name> relationship targets the asset, whose
 * fieldName is the grid's name. Each grid has a row of knobs, a toggle and a Field Name, listed
 * from the grids of the first and last files of the sequence when the file changes and saved with
 * the project, so loading one does not read the files. A row whose grid the files no longer have
 * is hidden rather than deleted, so its values and the undo history of its knobs outlive a file
 * change. The files are listed on a worker and the result applied on the main thread. A sequence
 * maps output frames onto files as Read does, and authors filePath and extent as time samples; a
 * frame Black makes is one the volume is invisible at.
 **/
class USDVolume
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDVOLUME,
        .label = "USDVolume",
        .description = "Create a scene holding a volume prim that reads an OpenVDB file or frame sequence. Every grid of the "
                       "file is bound to the volume as a field, which a toggle per grid turns off and a Field Name renames; "
                       "renderers load the fields their volume shader reads. The extent comes from the grids' bounds. A "
                       "sequence (#### or %04d) maps frames onto files as Read does, writing the file and extent as time "
                       "samples. In the 3D viewer a selected volume shows its bounding box, and a click anywhere inside that "
                       "box selects the volume, whichever renderer draws the view: the viewer picks volumes by their boxes, "
                       "not by their density, so a click on an empty part of the box selects the volume too, and a prim "
                       "drawn in front of the box or inside it wins over it.",
        .grouping = PLUGIN_GROUP_USD_PRIMS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDVolume.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .primPathKnob = kSceneParamPrimPath,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDVolume(node);
    }

    explicit USDVolume(NodePtr node);
    virtual ~USDVolume();

    // A grid of the files, with which of the grids of its name it is, from 0 in file order. present
    // is false for a row kept, hidden, for a grid the current files do not have.
    struct GridEntry {
        VolumeFields::Grid grid;
        int occurrence = 0;
        bool present = true;
    };

    // The grid list knob's text for grids and back, one grid per line.
    static std::string encodeGridList(const std::vector<GridEntry>& grids);
    static std::vector<GridEntry> decodeGridList(const std::string& text);

    // The name a grid's row knobs start with: the grid's name in camel case, numbered past its first occurrence.
    static std::vector<std::string> getRowNames(const std::vector<GridEntry>& grids);

    // Whether a listing of the files started by a file change, Reload or a change on disk has yet
    // to be applied to the rows and the original frame range.
    bool isListingFiles() const;

private:
    struct Row {
        GridEntry entry;
        std::string name;
        KnobBoolWPtr enabled;
        KnobStringWPtr fieldName;
    };

    struct CachedGrids {
        FileIdentity identity;
        bool ok = false;
        std::vector<VolumeFields::Grid> grids;
        std::string error;
    };

    // What a worker found on disk for a pattern.
    struct FileListing {
        bool hasRange = false;
        int firstFrame = 1;
        int lastFrame = 1;
        // Every file of the pattern on disk.
        std::set<std::string> files;
        bool listedGrids = false;
        bool ok = true;
        std::string error;
        // The union of the grids of the first and last files, in the order first seen.
        std::vector<GridEntry> grids;
        std::map<std::string, CachedGrids> reads;
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onEffectCreated(bool mayCreateFileDialog,
                                 const CreateNodeArgs& args) OVERRIDE FINAL;
    virtual void onFilesReloaded() OVERRIDE FINAL;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual bool refreshFileDependencies(const std::vector<std::string>& paths) OVERRIDE FINAL;
    virtual void getFrameRange(double* first,
                               double* last) OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The file knob's value, anchored as SceneNodeAuthoring::getAnchoredFilePath() anchors it, frame tokens normalized.
    std::string currentPattern() const;

    // The frames of the sequence on disk; empty for a single file.
    std::set<int> getFramesOnDisk(const std::string& pattern) const;

    // The file to load at output frame, or why there is none.
    ReadTimeDomain::Result resolveFrame(const std::string& pattern,
                                        double frame,
                                        const std::set<int>& framesOnDisk,
                                        std::string* path) const;

    bool readGridsCached(const std::string& path,
                         std::vector<VolumeFields::Grid>* grids,
                         std::string* error) const;

    static FileListing listFiles(const std::string& pattern,
                                 const std::vector<std::string>& viewNames,
                                 bool listGrids);

    // Lists the files on a worker; with relistGrids, the rows are updated from their grids too.
    void startListing(bool relistGrids);
    void applyListing(int generation,
                      const FileListing& listing);

    // Shows the rows of grids, appending rows for new ones and hiding those of grids it lacks.
    void showGrids(const std::vector<GridEntry>& grids);

    // Makes the rows match grids, keeping the knobs of rows grids still has.
    void applyGridList(const std::vector<GridEntry>& grids);
    std::vector<Row> getRows() const;

    // Every row's grid, and the grid and Field Name of each row toggled on.
    void getRowValues(std::vector<GridEntry>* all,
                      std::vector<std::pair<GridEntry, std::string>>* enabled) const;

    bool authorLayer(const SceneLayerEdit& edit,
                     std::vector<std::string>* warnings,
                     std::string* errorMessage) const;

    KnobStringWPtr _primPath;
    KnobFileWPtr _file;
    KnobButtonWPtr _reload;
    KnobGroupWPtr _gridsGroup;
    KnobStringWPtr _gridList;
    KnobIntWPtr _originalFrameRange;
    ReadTimeDomainKnobs _timeDomain;
    SceneTransformKnobs _transform;
    KnobDoubleWPtr _pivot;

    mutable std::mutex _rowsLock;
    std::vector<Row> _rows;
    // Why the last listing of the grids failed, shown until one succeeds.
    std::string _listingError;

    mutable std::mutex _cacheLock;
    mutable std::map<std::string, CachedGrids> _gridCache;

    std::atomic<bool> _guiRefreshPending { false };
    std::atomic<int> _listingGeneration { 0 };
    std::atomic<int> _appliedListing { 0 };
    std::atomic<bool> _relistPending { false };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDVolume_h
