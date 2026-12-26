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

#include "ParticleKernelGraph.h"

#include <QString>
#include <QStringList>

#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Network/Kernel/KernelCodegen.h"

NATRON_NAMESPACE_ENTER

const ParticleKernelContext&
ParticleKernelContext::instance()
{
    static const ParticleKernelContext context;

    return context;
}

std::string
ParticleKernelContext::getName() const
{
    return "particles";
}

std::unique_ptr<KernelBinding>
ParticleKernelContext::createBinding(int /*domain*/) const
{
    return GeoKernelContext::instance().createGeoBinding(eGeoAttribClassPoint);
}

const std::vector<KernelContextBuiltin>&
ParticleKernelContext::getBuiltins() const
{
    static const std::vector<KernelContextBuiltin> builtins = {
        { "ptnum", "int" },
        { "numpt", "int" },
        { "Frame", "float" },
        { "Time", "float" },
        { "TimeInc", "float" },
    };

    return builtins;
}

const std::vector<KernelContextAttribute>&
ParticleKernelContext::getStandardAttributes() const
{
    static const std::vector<KernelContextAttribute> attributes = {
        { "P", "vector" },
        { kGeoParticleAttrVelocity, "vector" },
        { kGeoParticleAttrForce, "vector" },
        { kGeoParticleAttrId, "int" },
        { kGeoParticleAttrAge, "float" },
        { kGeoParticleAttrLife, "float" },
        { kGeoParticleAttrMass, "float" },
        { kGeoParticleAttrPscale, "float" },
        { kGeoParticleAttrDead, "int" },
        { kGeoParticleAttrColour, "vector" },
        { kGeoParticleAttrAlpha, "float" },
    };

    return attributes;
}

std::string
ParticleKernelContext::getInputLabel(int inputNb) const
{
    return (inputNb >= 0) && (inputNb < getInputCount()) ? "Input " + std::to_string(inputNb) : std::string();
}

std::string
ParticleKernelContext::readInputBuiltin(int inputNb,
                                        const std::string& name) const
{
    if ((inputNb > 0) && (name == "numpt")) {
        return "npoints(" + std::to_string(inputNb) + ")";
    }

    return "@" + name;
}

ParticleKernelGraph::ParticleKernelGraph(const NodePtr& node)
    : GeoKernelGraph(node)
    , _gpuForm(this, [this](double time, ViewIdx view, const GeoDetail* particles, GeoKernelSetup* setup) { gpuKernelSetup(time, view, particles, setup); }, "the network does not compile: ")
{
}

ParticleKernelGraph::~ParticleKernelGraph()
{
}

std::string
ParticleKernelGraph::getPluginDescription() const
{
    return "Builds a particle kernel from a network of nodes, for the body of a particle solver. Dive into "
           "the node to add nodes and connect their ports. The kernel runs once for each particle of "
           "Input 0, to add to force, edit v or any other attribute, or set dead to remove a particle, "
           "and Input 1 supplies a second geometry to read. TimeInc is the substep's length in seconds. "
           "The Input 0 and Input 1 nodes inside read the particle the kernel runs on, and the point "
           "with the same number of the second geometry.";
}

void
ParticleKernelGraph::getPluginGrouping(std::list<std::string>* grouping) const
{
    const QStringList levels = QString::fromUtf8(PLUGIN_GROUP_PARTICLES).split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString& level : levels) {
        grouping->push_back(level.toStdString());
    }
}

void
ParticleKernelGraph::getPluginSearchAliases(std::vector<std::string>* aliases) const
{
    aliases->push_back("particlevop");
    aliases->push_back("vop");
}

void
ParticleKernelGraph::gpuKernelSetup(double time,
                                    ViewIdx view,
                                    const GeoDetail* particles,
                                    GeoKernelSetup* setup) const
{
    KernelGenOptions options;
    if (particles) {
        options.attributeExists = [particles](const std::string& name) { return geoKernelFindsAttribute(*particles, eGeoAttribClassPoint, name); };
    } else {
        useCookedAttributes(&options, nullptr);
    }
    KernelGenResult generated;
    (void)kernelSetup(time, view, options.attributeExists, &generated, setup);
}

void
ParticleKernelGraph::gpuResidentAttributes(double time,
                                           ViewSpec view,
                                           std::vector<GeoAttributeDesc>* attributes) const
{
    _gpuForm.gpuResidentAttributes(time, view, attributes);
}

bool
ParticleKernelGraph::gpuReadsSideInputs(double time,
                                        ViewSpec view) const
{
    return _gpuForm.gpuReadsSideInputs(time, view);
}

bool
ParticleKernelGraph::gpuFormRuns(double time,
                                 ViewSpec view,
                                 std::string* reason) const
{
    return _gpuForm.gpuFormRuns(time, view, reason);
}

ParticleGpuStatusEnum
ParticleKernelGraph::gpuFormReady(double time,
                                  ViewSpec view,
                                  const std::function<bool()>& aborted,
                                  std::string* reason) const
{
    return _gpuForm.gpuFormReady(time, view, aborted, reason);
}

ParticleGpuStatusEnum
ParticleKernelGraph::recordGpuForm(ParticleGpuState& state,
                                   gpu::GpuRecordContext& context,
                                   double time,
                                   ViewSpec view,
                                   bool byPassCache,
                                   std::string* error) const
{
    return _gpuForm.recordGpuForm(state, context, time, view, byPassCache, error);
}

NATRON_NAMESPACE_EXIT
