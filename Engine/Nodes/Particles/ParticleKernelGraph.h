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

#ifndef Engine_Nodes_Particles_ParticleKernelGraph_h
#define Engine_Nodes_Particles_ParticleKernelGraph_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <list>
#include <memory>
#include <string>
#include <vector>

#include "Engine/Nodes/Geometry/GeoKernelGraph.h"
#include "Engine/Nodes/Network/Kernel/KernelContext.h"
#include "Engine/Nodes/Particles/ParticleGpuForm.h"
#include "Engine/Nodes/Particles/ParticleKernelGpuForm.h"

#define PLUGINID_NATRON_PARTICLEKERNELGRAPH "ParticleKernelGraph"

#define kKernelContextIdParticle "particle"

NATRON_NAMESPACE_ENTER

/**
 * @brief The kernel context of particles: programs run over the points of the particles of
 * Input 0, binding as geometry points, and Input 1 supplies a second geometry to read. The
 * standard attributes are the particle attributes.
 **/
class ParticleKernelContext
    : public KernelContext {
public:
    static const ParticleKernelContext& instance();

    virtual std::string getName() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::string getId() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return kKernelContextIdParticle;
    }

    // A geometry point binding whatever domain is asked for: particles run over points only.
    virtual std::unique_ptr<KernelBinding> createBinding(int domain) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual const std::vector<KernelContextBuiltin>& getBuiltins() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual const std::vector<KernelContextAttribute>& getStandardAttributes() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual int getInputCount() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return 2;
    }

    virtual std::string getInputLabel(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Input 1's point count through npoints(1); the point number and time are input 0's.
    virtual std::string readInputBuiltin(int inputNb,
                                         const std::string& name) const OVERRIDE FINAL WARN_UNUSED_RETURN;
};

/**
 * @brief A kernel graph for the body of a particle solver: the kernel nodes inside make one
 * program that runs over every particle of Input 0, always over points, and Input 1 supplies a
 * second geometry to read. Its Context, Input and Output nodes list the particle attributes. In
 * a solver running on the GPU the program runs on the resident particles, unless a node inside
 * has no GPU form, which runs the solver on the CPU.
 **/
class ParticleKernelGraph
    : public GeoKernelGraph,
      public ParticleGpuForm {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new ParticleKernelGraph(n);
    }

    explicit ParticleKernelGraph(const NodePtr& node);

    virtual ~ParticleKernelGraph();

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return PLUGINID_NATRON_PARTICLEKERNELGRAPH;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Particle Kernel Graph";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE FINAL;

    virtual void getPluginSearchAliases(std::vector<std::string>* aliases) const OVERRIDE FINAL;

    virtual const KernelContext& getKernelContext() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return ParticleKernelContext::instance();
    }

protected:
    virtual bool runsOverPointsOnly() const OVERRIDE FINAL
    {
        return true;
    }

private:
    virtual void gpuResidentAttributes(double time,
                                       ViewSpec view,
                                       std::vector<GeoAttributeDesc>* attributes) const OVERRIDE FINAL;
    virtual bool gpuReadsSideInputs(double time,
                                    ViewSpec view) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool gpuFormRuns(double time,
                             ViewSpec view,
                             std::string* reason) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual ParticleGpuStatusEnum gpuFormReady(double time,
                                               ViewSpec view,
                                               const std::function<bool()>& aborted,
                                               std::string* reason) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual ParticleGpuStatusEnum recordGpuForm(ParticleGpuState& state,
                                                gpu::GpuRecordContext& context,
                                                double time,
                                                ViewSpec view,
                                                bool byPassCache,
                                                std::string* error) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief GeoKernelGraph::kernelSetup() for the GPU form, the attributes read from particles
     * when given, otherwise as the last cook's input had them.
     **/
    void gpuKernelSetup(double time,
                        ViewIdx view,
                        const GeoDetail* particles,
                        GeoKernelSetup* setup) const;

    ParticleKernelGpuForm _gpuForm;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleKernelGraph_h
