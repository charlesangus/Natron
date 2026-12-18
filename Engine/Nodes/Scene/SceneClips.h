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

#ifndef Engine_Nodes_Scene_SceneClips_h
#define Engine_Nodes_Scene_SceneClips_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <string>
#include <vector>

#include <QString>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Reading a numbered file sequence as USD value clips: the files of a frame-number pattern
 * are listed, and clip metadata on one prim maps each stage time to the file, and the time in it,
 * that supplies the prim's time samples. USD opens a clip file when a value is first read from
 * it, so a long sequence composes without opening every file.
 **/
namespace SceneClips {
enum MissingFramesEnum {
    eMissingFramesError = 0,
    eMissingFramesHoldPrevious
};

enum ManifestEnum {
    eManifestFirstFile = 0,
    eManifestAllFiles,
    eManifestFromFile
};

enum TimeInFileEnum {
    eTimeInFileAutomatic = 0,
    eTimeInFileFrameNumber
};

struct FrameFile {
    int number = 0;
    std::string path;
};

/**
 * @brief The files on disk the frame-number pattern names, in frame order, one per frame: of a
 * pattern also naming views, the lowest view's. The listing is FileStampRegistry's, the one the
 * pattern's file stamp hashes, so it changes only when that stamp is invalidated.
 **/
std::vector<FrameFile> listFrames(const std::string& pattern);

struct ClipFile {
    int number = 0;
    std::string path;
    // The frames the file covers from its number on, up to the next file used.
    int span = 1;
    /**
     * @brief The frames of span the file's own samples cover. Past them, over a gap or a frame
     * step, it holds its last sample until the next file rather than blending into it.
     **/
    int ownFrames = 1;
};

struct Sequence {
    std::vector<ClipFile> files;
    std::vector<std::string> warnings;
};

struct DiscoverArgs {
    std::string pattern;
    int startFrame = 1;
    int endFrame = 1;
    int frameStep = 1;
    int framesPerFile = 1;
    MissingFramesEnum missingFrames = eMissingFramesError;
};

/**
 * @brief The files of the sequence used: the numbers from startFrame to endFrame every
 * framesPerFile x frameStep frames, each covering that many frames. A missing number is an error
 * naming it, or with Hold Previous, extends the file before it over the gap. pattern must be
 * absolute. Opens no file. False with *errorMessage set when there is no sequence to read.
 **/
bool discover(const DiscoverArgs& args,
              Sequence* sequence,
              std::string* errorMessage);

struct AuthorArgs {
    PXR_NS::SdfLayerRefPtr layer;
    // The prim of layer the clips are authored on, as an over where layer lacks it.
    PXR_NS::SdfPath clipPrimPath;
    std::string clipSet = "default";
    // The prim of each clip file whose time samples the clip prim reads.
    PXR_NS::SdfPath clipSourcePrim;
    Sequence sequence;
    TimeInFileEnum timeInFile = eTimeInFileAutomatic;
    bool loop = false;
    int loopUntilFrame = 0;
    bool loopEndsMatch = false;
    ManifestEnum manifest = eManifestFirstFile;
    std::string manifestFile;
    // The rate of the template file; a clip file at another rate is warned about.
    double timeCodesPerSecond = 24.;
    /**
     * @brief The rate of layer's time, 0 for timeCodesPerSecond. A file's time advances by the
     * same seconds as the stage's, so at another rate by other time codes.
     **/
    double stageTimeCodesPerSecond = 0.;
    // The time in layer at which a project frame number shows.
    std::function<double(double)> stageTimeOfFrame;
    // Polled between file opens.
    std::function<bool()> cancelled;
};

struct AuthorResult {
    // Must outlive every stage composing the layer: the clips name it by identifier.
    PXR_NS::SdfLayerRefPtr manifest;
    PXR_NS::VtVec2dArray active;
    PXR_NS::VtVec2dArray times;
    std::vector<std::string> warnings;
    bool cancelled = false;
};

/**
 * @brief Authors args.sequence as the clip set args.clipSet on args.clipPrimPath of args.layer:
 * the asset paths, the clip prim path, the active clip and the clip time of each stage time, and
 * a manifest. With Automatic time in file, a file's clip time is its first time sample (its start
 * time code without samples, its number without either); only the first and last files are
 * opened when they agree on how their numbers map to their times, else every file is. Alembic
 * files take their numbers, as with Frame Number, and warn when that differs from Automatic. A
 * loop repeats the sequence until loopUntilFrame; with loopEndsMatch each pass but the last
 * leaves out what repeats the first frame: the last file's last own frame and any frames it is
 * held over. The files opened are checked for time samples and for their rate. False with
 * *errorMessage set when it fails, or with result->cancelled when args.cancelled() turned true.
 **/
bool author(const AuthorArgs& args,
            AuthorResult* result,
            std::string* errorMessage);

/**
 * @brief A digest of what the warnings of author() depend on, beside the files' content: a
 * node keeps the warnings of its last authoring under it, to show them again when a memoized
 * layer is returned without authoring it.
 **/
U64 getWarningsKey(const AuthorArgs& args,
                   const std::string& templatePath);

/**
 * @brief The Sequence toggle and the group of sequence knobs USDRead and USDReference share.
 **/
struct Knobs {
    // The node's File knob, set before create(): its dialog picks a sequence only while Sequence is on.
    KnobFileWPtr file;
    KnobBoolWPtr sequence;
    KnobGroupWPtr group;
    KnobStringWPtr clipPrimPath;
    KnobStringWPtr clipSourcePrim;
    KnobStringWPtr clipSet;
    KnobFileWPtr templateFile;
    KnobIntWPtr startFrame;
    KnobIntWPtr endFrame;
    KnobIntWPtr frameStep;
    KnobIntWPtr framesPerFile;
    KnobChoiceWPtr missingFrames;
    KnobChoiceWPtr manifest;
    KnobFileWPtr manifestFile;
    KnobChoiceWPtr timeInFile;
    KnobBoolWPtr loop;
    KnobIntWPtr loopUntilFrame;
    KnobBoolWPtr loopEndsMatch;
    KnobDoubleWPtr frameOffset;

    /**
     * @brief Creates the knobs on page. withClipPrimPath adds Clip Prim Path, for a node with no
     * prim path of its own; withFrameOffset adds Frame Offset, for one with no frame offset.
     * clipSourcePrimHint is the tooltip's sentence on what an empty Clip Source Prim reads.
     **/
    void create(KnobHolder* holder,
                const KnobPagePtr& page,
                bool withClipPrimPath,
                bool withFrameOffset,
                const QString& clipSourcePrimHint);

    // Gives the node's Reload button to the file knobs here, which then show no reload icon.
    void setReloadButton(const KnobButtonPtr& button);

    bool isOn() const;

    bool owns(const KnobI* knob) const;

    // Whether a change of knob can change which file is the template.
    bool movesTemplate(const KnobI* knob) const;

    void refreshVisibility();

    DiscoverArgs getDiscoverArgs(const std::string& pattern) const;

    /**
     * @brief The file the sequence's scene graph comes from: Template File, else the first file
     * of the sequence used. Empty with *errorMessage set when there is none.
     **/
    std::string getTemplatePath(const std::string& pattern,
                                std::string* errorMessage) const;

    // Fills args with everything but the layer, the prim paths, the sequence and the time mapping.
    void fillAuthorArgs(AuthorArgs* args) const;

    void setRangeFromDisk(const std::string& pattern);

    /**
     * @brief After a re-scan of the directory: a Start Frame or End Frame that was the first or
     * last frame on disk before follows it to where it is now.
     **/
    void followRange(const std::vector<FrameFile>& before,
                     const std::vector<FrameFile>& after);
};
} // namespace SceneClips

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneClips_h
