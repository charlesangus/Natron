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

#ifndef Gui_PhotoLoupe_h
#define Gui_PhotoLoupe_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Shows photos in the active Viewer without touching the open project: each shown photo is
 * a hidden node outside the project's node list, connected to a free input of the Viewer and made
 * its A (and, with two photos, B) input with the wipe on. close() removes them and puts back the
 * Viewer's inputs, wipe and clip setting as show() found them.
 *
 * Each shown photo is a hidden Group. For an image it holds a Read on the file and, for a camera
 * raw file, the default Develop RAW chain under it (RawDevelop::buildHeadlessChain()). For a take
 * it holds the take's project file, and the picture is the RenderOutput whose purpose is
 * "thumbnail", else the first RenderOutput by name, else what the take's first Viewer shows. The
 * Group's Output is fed by that picture through a Crop to its display window with black past it,
 * so nothing outside the display window is drawn, whatever edge mode the picture carries. Nothing here edits the project's
 * nodes; the Viewer's input connections and knobs are what change, and close() undoes that. While
 * open, a save writes the Viewer's knobs as show() found them and no connection to a photo.
 * Main thread only.
 **/
class PhotoLoupe {
public:
    struct Source {
        std::string imagePath;
        bool isTake = false;
        std::string takeFile; ///< with isTake, the take's project file, as catalogTakeName() names it
    };

    explicit PhotoLoupe(Gui* gui);

    ~PhotoLoupe();

    PhotoLoupe(const PhotoLoupe&) = delete;
    PhotoLoupe& operator=(const PhotoLoupe&) = delete;

    /// One or two sources: one fills A, two fill A and B with the wipe on. Returns the error,
    /// empty on success; on failure the loupe is closed unless it already showed sources, which
    /// stay.
    std::string show(const std::vector<Source>& sources);

    /// Restores the Viewer and, when rerender is true, renders it again. Does nothing when closed.
    /// Pass false when the project is being torn down: its viewers are aborted and about to quit.
    void close(bool rerender = true);

    bool isOpen() const;

    /// Sources shown, 0 when closed.
    int count() const;

    /// What slot (0 is A, 1 is B) shows, e.g. "read:/a/b.jpg" or "take:/a/b.jpg.v001.ntpz#Out".
    std::string description(int slot) const;

    /// The Viewer input slot is connected to, -1 when it is not shown.
    int viewerInput(int slot) const;

    /// Width and height of what slot outputs at the current frame, 0 when unknown.
    int outputWidth(int slot) const;
    int outputHeight(int slot) const;

    /// The container node of slot, null when it is not shown.
    NodePtr container(int slot) const;

private:
    struct LoanedViewerKnobs;

    struct Slot {
        NodePtr root;
        Source source;
        std::string description;
        int viewerInput = -1;
    };

    ViewerTab* findViewerTab() const;
    ViewerTab* activeOrRecentViewerTab() const;
    std::string build(const Source& source, Slot* slot);
    NodePtr createContainer(NodeGroupPtr* group);
    std::string buildRead(const Source& source, Slot* slot);
    std::string buildTake(const Source& source, Slot* slot);
    void release(Slot* slot, const NodePtr& viewerNode);
    int freeViewerInput(const NodePtr& viewerNode, int skip) const;
    void loanProjectState(const NodePtr& viewerNode);
    void returnProjectState();

    Gui* _gui;
    Slot _slots[2];
    int _count = 0;
    bool _open = false;
    NodeWPtr _viewerNode;
    int _previousA = -1;
    int _previousB = -1;
    int _previousOperator = 0;
    bool _previousClip = false;
    bool _previousAutoFormat = false;
    double _previousWipeX = 0.;
    double _previousWipeY = 0.;
    double _previousWipeAmount = 1.;
    double _previousWipeAngle = 0.;
    bool _hasPreviousWipe = false;
    int _serial = 0;
    std::shared_ptr<const LoanedViewerKnobs> _loaned;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_PhotoLoupe_h
