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

#include "GeoKernelGraph.h"

#include <list>
#include <string>
#include <vector>

#include <QString>
#include <QStringList>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelPortTypes.h"

NATRON_NAMESPACE_ENTER

const GeoKernelContext&
GeoKernelContext::instance()
{
    static const GeoKernelContext context;

    return context;
}

std::string
GeoKernelContext::getName() const
{
    return "geometry";
}

std::unique_ptr<GeoKernelBinding>
GeoKernelContext::createGeoBinding(GeoAttribClassEnum runOver,
                                   const GeoKernelParameters* parameters) const
{
    return std::make_unique<GeoKernelBinding>(runOver, parameters);
}

std::unique_ptr<KernelBinding>
GeoKernelContext::createBinding(int domain) const
{
    return createGeoBinding(GeoAttribClassEnum(domain));
}

const std::vector<KernelContextBuiltin>&
GeoKernelContext::getBuiltins() const
{
    static const std::vector<KernelContextBuiltin> builtins = {
        { "ptnum", "int" },
        { "primnum", "int" },
        { "vtxnum", "int" },
        { "elemnum", "int" },
        { "numpt", "int" },
        { "numprim", "int" },
        { "numvtx", "int" },
        { "numelem", "int" },
        { "Frame", "float" },
        { "Time", "float" },
        { "TimeInc", "float" },
    };

    return builtins;
}

const std::vector<KernelContextAttribute>&
GeoKernelContext::getStandardAttributes() const
{
    static const std::vector<KernelContextAttribute> attributes = {
        { "P", "vector" },
        { "N", "vector" },
        { "Cd", "vector" },
        { "v", "vector" },
        { "force", "vector" },
        { "id", "int" },
    };

    return attributes;
}

std::string
GeoKernelContext::getInputLabel(int inputNb) const
{
    if (inputNb == 0) {
        return "Source";
    }

    return inputNb == 1 ? "Second" : std::string();
}

GeoKernelGraph::GeoKernelGraph(const NodePtr& node)
    : NetworkBuilder(node, builderTargets())
{
}

GeoKernelGraph::~GeoKernelGraph()
{
}

std::vector<std::string>
GeoKernelGraph::builderTargets()
{
    return { kKernelTarget };
}

std::string
GeoKernelGraph::getPluginDescription() const
{
    return "Builds a geometry kernel from a network of nodes. Dive into the node to add nodes and "
           "connect their ports. The kernel runs once for each point, primitive or vertex of the "
           "Source geometry, or once for the whole geometry, and Second supplies a second geometry "
           "to read.";
}

void
GeoKernelGraph::getPluginGrouping(std::list<std::string>* grouping) const
{
    const QStringList levels = QString::fromUtf8(PLUGIN_GROUP_GEOMETRY_SCRIPT).split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString& level : levels) {
        grouping->push_back(level.toStdString());
    }
}

void
GeoKernelGraph::initializeKnobs()
{
    NodeGroup::initializeKnobs();

    KnobPagePtr page = AppManager::createKnob<KnobPage>(this, tr("Controls"));

    KnobChoicePtr runOver = AppManager::createKnob<KnobChoice>(this, tr("Run Over"));
    runOver->setName(kGeoKernelGraphParamRunOver);
    runOver->setHintToolTip(tr("What the kernel runs once for: each point, each primitive, each vertex, or the "
                               "geometry as a whole. @name attributes read and write that class.")
                                .toStdString());
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("points", tr("Points").toStdString(), tr("Run once per point.").toStdString()));
    options.push_back(ChoiceOption("primitives", tr("Primitives").toStdString(), tr("Run once per primitive.").toStdString()));
    options.push_back(ChoiceOption("vertices", tr("Vertices").toStdString(), tr("Run once per vertex.").toStdString()));
    options.push_back(ChoiceOption("detail", tr("Detail").toStdString(), tr("Run once for the whole geometry.").toStdString()));
    runOver->populateChoices(options);
    runOver->setDefaultValue(0);
    runOver->setAnimationEnabled(false);
    page->addKnob(runOver);
    _runOver = runOver;

    KnobStringPtr group = AppManager::createKnob<KnobString>(this, tr("Group"));
    group->setName(kGeoKernelGraphParamGroup);
    group->setHintToolTip(tr("When set, the kernel runs only for the members of this group of the Run Over class; "
                             "the others pass through unchanged. Ignored when running over the detail.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;
}

void
GeoKernelGraph::populateNewGraph()
{
    const NodeGroupPtr graph = std::dynamic_pointer_cast<NodeGroup>(shared_from_this());
    if (!graph || getNInputs() > 0) {
        return;
    }
    const GeoKernelContext& context = GeoKernelContext::instance();
    for (int i = 0; i < context.getInputCount(); ++i) {
        CreateNodeArgs args(PLUGINID_NATRON_INPUT, graph);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        // A saved project lists a group's nodes sorted by script name and a load recreates the
        // inputs in that order, so the script names must sort in input order; the label is what shows.
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, "Input" + std::to_string(i + 1));
        const NodePtr input = getApp()->createNode(args);
        if (input) {
            input->setLabel(context.getInputLabel(i));
        }
    }
    for (const char* pluginId : { PLUGINID_KERNEL_CONTEXT, PLUGINID_KERNEL_OUTPUT }) {
        CreateNodeArgs args(pluginId, graph);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        ignore_result(getApp()->createNode(args));
    }
}

StatusEnum
GeoKernelGraph::renderGeometry(const GeoRenderActionArgs& args,
                               GeoDetailConstPtr* outputDetail,
                               std::string* errorMessage)
{
    const GeoDetailConstPtr source = args.getInputDetail(0);
    if (!source) {
        *errorMessage = getScriptName_mt_safe() + ": no geometry on input Source";

        return eStatusFailed;
    }
    *outputDetail = source;

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
