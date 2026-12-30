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

#ifndef Engine_ViewerProcess_h
#define Engine_ViewerProcess_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/ChoiceOption.h"
#include "Engine/EngineFwd.h"
#include "Engine/RenderContext.h"

// Entry ids no node name can take: a group may be called None.
#define kViewerProcessChoiceProjectDefault "#projectDefault"
#define kViewerProcessChoiceNone "#none"

#define kViewerProcessOutputSceneLinear "sceneLinear"
#define kViewerProcessOutputDisplayEncoded "displayEncoded"

#define kViewerProcessGainBefore "beforeProcess"
#define kViewerProcessGainAfter "afterProcess"

NATRON_NAMESPACE_ENTER

/**
 * @brief A Viewer Process is a group containing a ViewerProcessInput that a viewer renders in
 * place of its input: the group's output, with the ViewerProcessInput outputting the viewer's
 * input. Anything else rendering what a viewer shows, such as an export, renders the same root
 * under the same context to get the same pixels.
 **/
class ViewerProcess {
public:
    enum GainOrderEnum {
        eGainOrderBeforeProcess = 0,
        eGainOrderAfterProcess
    };

    struct Resolved {
        // The full name of the group the viewer's choice names, empty for no process.
        std::string name;
        NodePtr group;
        // What feeds the group's Output, which the viewer renders; null for no process.
        NodePtr root;
        // The choice names a group that is gone, holds no ViewerProcessInput or feeds nothing to
        // its Output: the viewer shows its input without a process and says why.
        bool missing = false;
        // The process outputs display-encoded values: the viewer's display transform is skipped.
        bool displayEncoded = false;
        GainOrderEnum gainOrder = eGainOrderBeforeProcess;

        bool active() const
        {
            return bool(root);
        }
    };

    /**
     * @brief What viewer's Viewer Process, Process Output and Gain Order knobs, with the project's
     * Viewer Process behind Project Default, resolve to: no process while Enable Viewer Process is
     * off.
     **/
    static Resolved resolve(const ViewerInstance* viewer) WARN_UNUSED_RETURN;

    /**
     * @brief As resolve() for a group name: a choice of the viewer's knob, with projectChoice the
     * project's choice behind kViewerProcessChoiceProjectDefault.
     **/
    static Resolved resolveChoice(const AppInstancePtr& app,
                                  const std::string& choice,
                                  const std::string& projectChoice) WARN_UNUSED_RETURN;

    /**
     * @brief Whether input, the viewer's input, can be shown through resolved: never when the
     * process group's output would feed back into it, as when input is the group, inside it or
     * downstream of it.
     **/
    static bool canProcess(const Resolved& resolved,
                           const NodePtr& input) WARN_UNUSED_RETURN;

    /**
     * @brief Whether node is a group holding a ViewerProcessInput, anywhere inside it.
     **/
    static bool isViewerProcessGroup(const NodePtr& node) WARN_UNUSED_RETURN;

    /**
     * @brief The groups of app's project, nested ones included, that isViewerProcessGroup() takes,
     * by full name.
     **/
    static std::vector<NodePtr> listGroups(const AppInstancePtr& app) WARN_UNUSED_RETURN;

    /**
     * @brief The entries of a Viewer Process choice: Project Default when withProjectDefault,
     * None, then listGroups() by full name.
     **/
    static std::vector<ChoiceOption> choiceOptions(const AppInstancePtr& app,
                                                   bool withProjectDefault) WARN_UNUSED_RETURN;

    /**
     * @brief base with the entries a ViewerProcessInput reads: input's full name and inputHash,
     * the hash of input under its own context, which moves whenever what input outputs does,
     * and gain unless applyGain is false.
     **/
    static RenderContextPtr buildRenderContext(const RenderContextPtr& base,
                                               const NodePtr& input,
                                               U64 inputHash,
                                               bool applyGain,
                                               double gain) WARN_UNUSED_RETURN;

    /**
     * @brief The node context names as the viewer's input, null when it names none or no node
     * has that full name in app; *gain is the gain it sets, 1 when none.
     **/
    static NodePtr inputOf(const AppInstancePtr& app,
                           const RenderContextPtr& context,
                           double* gain) WARN_UNUSED_RETURN;

    /**
     * @brief Whether node is member, or a group member sits in at any depth.
     **/
    static bool isInsideGroupOf(const NodePtr& node,
                                const NodePtr& member) WARN_UNUSED_RETURN;

    /**
     * @brief The names buildRenderContext() sets.
     **/
    static RenderContextReadSet contextNames() WARN_UNUSED_RETURN;

    /**
     * @brief Refreshes the Viewer Process menus of app's project and viewers and what each viewer
     * follows of its process. Main thread.
     **/
    static void refreshAll(const AppInstancePtr& app);

    /**
     * @brief A node of app was created, deleted, activated or deactivated: refreshAll() runs once
     * the main thread's event loop next runs, however many changes came first, and not while a
     * project loads.
     **/
    static void onGraphChanged(const AppInstancePtr& app);

    /**
     * @brief Points every Viewer Process choice of app naming oldFullName, or a group inside it,
     * at newFullName, then refreshes the menus. Main thread.
     **/
    static void onNodeRenamed(const AppInstancePtr& app,
                              const std::string& oldFullName,
                              const std::string& newFullName);

    /**
     * @brief choice with a leading oldFullName, a whole name or a parent's, replaced by
     * newFullName; choice itself otherwise.
     **/
    static std::string renamedChoice(const std::string& choice,
                                     const std::string& oldFullName,
                                     const std::string& newFullName) WARN_UNUSED_RETURN;

    /**
     * @brief Creates, in collection (the project when null) and as one undo step, a group holding a
     * ViewerProcessInput feeding the group's Output: an identity Viewer Process to build on.
     **/
    static NodePtr createGroup(const AppInstancePtr& app,
                               const NodeCollectionPtr& collection) WARN_UNUSED_RETURN;

    /**
     * @brief Turns group into a Viewer Process, as one undo step: in place of each of its Input
     * nodes it puts a ViewerProcessInput feeding what the Input fed, so that a group made from a
     * selection runs that selection on the viewer's image. Adds a ViewerProcessInput feeding the
     * Output when the group has no Input. False when group is not a group.
     **/
    static bool convertGroup(const NodePtr& group);
};

NATRON_NAMESPACE_EXIT

#endif // Engine_ViewerProcess_h
