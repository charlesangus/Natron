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

#ifndef Engine_Photo_RenderOutputAttach_h
#define Engine_Photo_RenderOutputAttach_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <optional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief What the caller (a preset) supplies for the files written. A field set here wins. A
 * RenderOutput that has Use Output Settings on supplies the fields left unset here, except those
 * at their neutral value (resize None, bit depth Auto, colourspace Project default); anything
 * still unset takes the defaults. A RenderOutput with Use Output Settings off supplies nothing.
 **/
/// The display and view a viewer shows an image through, for writing files that look the same.
struct RenderOutputViewTransform {
    std::string display; ///< empty takes the project's default display
    std::string view; ///< empty takes the project's default view
    std::string look; ///< empty applies no look
};

/// What a display-referred file attached to a RenderOutput prints at unless told otherwise.
constexpr int kRenderOutputDefaultPixelsPerInch = 300;

struct RenderOutputOverrides {
    /// The folder the files are written to. Required.
    std::string folder;

    /// File name template tokens. {date} is today's date (yyyyMMdd) when empty; the others are
    /// empty when empty.
    std::string stem;
    std::string sourceExtension; ///< {ext}
    std::string take;
    std::string version;
    std::string date;

    /// Output settings; unset ones come from the RenderOutput, then fall back to the Write's own
    /// defaults, except the file type (jpg when writable) and the template (RenderOutput's default).
    std::optional<std::string> fileType; ///< a writable file extension
    std::optional<std::string> resize; ///< a kRenderOutputResize* id
    std::optional<int> resizeValue;
    std::optional<std::string> outputColourspace; ///< a colourspace menu id
    std::optional<std::string> bitDepth; ///< a bit depth id, as NativeWrite's
    std::optional<int> quality;
    /// The resolution a display-referred file states, kRenderOutputDefaultPixelsPerInch when
    /// unset; 0 states none. Scene-referred files never state one.
    std::optional<int> pixelsPerInch;
    std::optional<std::string> fileNameTemplate;
    /// When set, a Write whose colourspace neither these overrides nor its RenderOutput set writes
    /// a display-referred file through this display and view (NativeWrite's Display and View).
    /// Scene-referred files never go through it: with no colourspace set, a float file (EXR) is
    /// written in the colourspace the config's file rules give its path, else the scene_linear
    /// role, and a log file keeps the Write's default.
    std::optional<RenderOutputViewTransform> viewTransform;
};

struct RenderOutputAttachResult {
    /// The Write nodes to render, one per matching RenderOutput, in a deterministic order.
    std::vector<NodePtr> writers;
    /// The absolute file each writer writes, in the same order.
    std::vector<std::string> files;
    /// Why nothing was attached. Empty on success.
    std::string error;

    bool ok() const
    {
        return error.empty() && !writers.empty();
    }
};

/**
 * @brief What one RenderOutput holds that decides the file attachOutputs() writes for it, read
 * from its knobs so the files can be planned away from the node.
 **/
struct RenderOutputDescription {
    std::string fullName; ///< the fully qualified node name
    std::string scriptName;
    std::string purpose;
    bool useOutputSettings = false;
    std::string fileType;
    std::string fileNameTemplate;
    std::optional<int> quality;
    std::string resize; ///< a kRenderOutputResize* id
    int resizeValue = 0;
    std::string bitDepth;
    std::string colourspace; ///< the colourspace menu's active id
    std::vector<std::string> colourspaces; ///< every id the colourspace menu offers
    std::vector<std::string> contextKeys; ///< four of each
    std::vector<std::string> contextValues;
};

/// Every RenderOutput of \p project, searching groups. Call from the main thread.
std::vector<RenderOutputDescription> describeRenderOutputs(const ProjectPtr& project);

/**
 * @brief The files attachOutputs() would write for the described RenderOutputs, in its order, or
 * an empty list and the error it would give. Touches no node, so any thread may call it.
 **/
std::string planOutputFiles(const std::vector<RenderOutputDescription>& outputs,
                            const std::vector<std::string>& purposes,
                            const RenderOutputOverrides& overrides,
                            std::vector<std::string>* files);

/**
 * @brief Adds, after every RenderOutput of \p project (searching groups) whose purpose is in
 * \p purposes (empty means all), a Reformat when its resize is set and a Write configured from
 * the merged settings. The RenderOutput's own output keeps feeding what it fed before.
 *
 * This edits \p project, so it must be a project the caller owns and will discard, such as a
 * copy loaded for a batch render, and never the user's open project.
 *
 * RenderOutputs with the same file name get their node name appended to it, and any name still
 * taken gets a counter. When no RenderOutput matches, the folder is empty, a file name or file
 * type would leave the folder or is not writable, or a resize mode is unknown or lacks a positive value, or a bit depth or
 * colourspace is not offered for the file written, the result is empty with an error naming the output, and the project is left untouched.
 **/
RenderOutputAttachResult attachOutputs(const ProjectPtr& project,
                                       const std::vector<std::string>& purposes,
                                       const RenderOutputOverrides& overrides);

NATRON_NAMESPACE_EXIT

#endif // Engine_Photo_RenderOutputAttach_h
