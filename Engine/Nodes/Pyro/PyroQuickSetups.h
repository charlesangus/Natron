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

#ifndef Engine_Nodes_Pyro_PyroQuickSetups_h
#define Engine_Nodes_Pyro_PyroQuickSetups_h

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
#include "Engine/UndoCommand.h"

NATRON_NAMESPACE_ENTER

enum PyroQuickSetupEnum {
    ePyroQuickSetupNone = 0,
    ePyroQuickSetupInitializeSources,
    ePyroQuickSetupInitializeSmoke,
    ePyroQuickSetupInitializeFire,
    ePyroQuickSetupInitializeExplosion,
    ePyroQuickSetupAddColorSource,
    ePyroQuickSetupReferenceBound,
    ePyroQuickSetupSetupSdfCollision,
    ePyroQuickSetupCreatePyroLook,
    ePyroQuickSetupCreateLights,
    ePyroQuickSetupCreateLightsCameras,
    ePyroQuickSetupCreateRenderStage,
    ePyroQuickSetupSharpenVolume,
    ePyroQuickSetupCacheSimulation,
    // The end of the PyroSolver menu, whose entries are the values below it; the entries after
    // this one exist only on the PyroBakeVolume menu.
    ePyroQuickSetupCount,
    ePyroQuickSetupCreateMaterial,
    ePyroQuickSetupBreakMaterialReferences,
    ePyroQuickSetupEnd
};

struct PyroQuickSetupInfo {
    PyroQuickSetupEnum setup;
    const char* id;
    const char* label;
    const char* description;
};

/** @brief The setups, in the order of the Quick Setups menu; the first is None. */
const std::vector<PyroQuickSetupInfo>& pyroQuickSetupInfos() WARN_UNUSED_RETURN;

/**
 * @brief The setups, in the order of the PyroBakeVolume Quick Setup menu; the first is None. An
 * entry's index is not its setup value: read PyroQuickSetupInfo::setup.
 **/
const std::vector<PyroQuickSetupInfo>& pyroBakeQuickSetupInfos() WARN_UNUSED_RETURN;

/** @brief One entry of a PyroSolver's Source Volumes list. */
struct PyroQuickSource {
    std::string volume;
    std::string target;
    int operation = 0; // PyroSourceOperation
    int rank = 0; // PyroSourceRank

    bool operator==(const PyroQuickSource& other) const
    {
        return volume == other.volume && target == other.target && operation == other.operation && rank == other.rank;
    }
};

/** @brief One entry of a PyroSolver's Export Fields list. */
struct PyroQuickExport {
    bool enabled = true;
    std::string field;
    int visualization = 0; // PyroExportVisualizationEnum

    bool operator==(const PyroQuickExport& other) const
    {
        return enabled == other.enabled && field == other.field && visualization == other.visualization;
    }
};

/**
 * @brief Builds the nodes of one Quick Setup around a PyroSolver and sets the solver's knobs the
 * setup needs, as one undoable step.
 *
 * Nothing changes until the first redo(). Created nodes sit beside the anchor; undo() takes them
 * out of the graph, restores the inputs and knob values it changed, and redo() puts them back.
 * Without an anchor the setup creates a solver in @p group first.
 *
 * The anchor is a PyroSolver, or a PyroBakeVolume for the setups of the bake menu. Anchored on a
 * bake node, Create Render Stage uses that node as the look rather than adding another, and
 * Sharpen Volume and Cache Simulation act on the PyroSolver feeding its input, or when none does,
 * add their node after the bake node. Main thread only.
 **/
class PyroQuickSetupCommand
    : public UndoCommand {
public:
    /**
     * @brief The command for @p setup, or null with @p error set when the setup is unknown, when
     * the anchor is the wrong kind of node for it, or when there is neither a solver nor a group
     * to create one in.
     * @param solver the PyroSolver or PyroBakeVolume node to build around, or null to create a
     * PyroSolver in @p group (not possible for the setups only the bake menu has).
     **/
    static std::shared_ptr<PyroQuickSetupCommand> create(PyroQuickSetupEnum setup,
                                                         const NodePtr& solver,
                                                         const NodeCollectionPtr& group,
                                                         std::string* error) WARN_UNUSED_RETURN;

    virtual ~PyroQuickSetupCommand();

    virtual void redo() OVERRIDE FINAL;

    virtual void undo() OVERRIDE FINAL;

    /** @brief The solver the setup builds around: the given one, the one it created, or the one feeding the given bake node; null when there is none. */
    NodePtr getSolver() const WARN_UNUSED_RETURN;

    /** @brief The nodes the setup created, solver included when it made one; empty before the first redo(). */
    NodesList getCreatedNodes() const WARN_UNUSED_RETURN;

    PyroQuickSetupCommand(PyroQuickSetupEnum setup,
                          const NodePtr& solver,
                          const NodeCollectionPtr& group);

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroQuickSetups_h
