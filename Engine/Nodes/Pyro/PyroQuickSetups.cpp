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

#include "PyroQuickSetups.h"

#include <algorithm>
#include <functional>

#include <QtCore/QtGlobal>

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/Pyro/PyroSource.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoFileCache.h"
#include "Engine/Nodes/Geometry/GeoMerge.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoToUSD.h"
#include "Engine/Nodes/Geometry/VDBFromPolygons.h"
#include "Engine/Nodes/Pyro/PyroBakeVolume.h"
#include "Engine/Nodes/Pyro/PyroPostProcess.h"
#include "Engine/Nodes/Pyro/PyroSolver.h"
#include "Engine/Nodes/Pyro/PyroSourceNode.h"
#include "Engine/Nodes/Pyro/VolumeRasterizeAttributes.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDVolumeMaterial.h"

NATRON_NAMESPACE_ENTER

namespace {

const double kSideStep = 150.;
const double kRowStep = 100.;

const char* const kSdfColliderName = "surface";
const char* const kBoundFieldName = "bound";

const double kFillLightIntensity = 0.3;
// About five voxels at the solver's default Voxel Size of 0.1, so the source stays inside its default bounds.
const double kEmitterRadius = 0.5;
const double kExplosionEmitterRadius = 0.3;
// A coarser solver widens the emitter to this many of its voxels in radius, so the rasterized source
// still covers whole voxels the solver keeps.
const double kMinimumEmitterVoxels = 3.;
// Room around the solver's box in the default camera's view.
const double kFramingMargin = 1.1;
const double kSharpeningAmount = 1.;

// The PyroSource's Initialize menu id of @p preset.
const char*
sourcePresetId(PyroSourceInitializeEnum preset)
{
    switch (preset) {
    case ePyroSourceInitializeCustom:
        return "custom";
    case ePyroSourceInitializeSmoke:
        return "smoke";
    case ePyroSourceInitializeFire:
        return "fire";
    case ePyroSourceInitializeBurn:
        return "burn";
    case ePyroSourceInitializeFuel:
        return "fuel";
    case ePyroSourceInitializeColor:
        return "color";
    }

    return "custom";
}

struct EdgeChange {
    NodeWPtr node;
    int inputNb;
    NodeWPtr before;
    NodeWPtr after;
};

struct KnobEdit {
    std::function<void()> apply;
    std::function<void()> revert;
};

void
setGuiInput(const NodePtr& node,
            int inputNb,
            const NodePtr& input)
{
    const NodePtr current = node->getGuiInput(inputNb);

    if (current == input) {
        return;
    }
    if (!input) {
        ignore_result(node->disconnectInput(inputNb));
    } else if (current) {
        ignore_result(node->replaceInput(input, inputNb));
    } else {
        ignore_result(node->connectInput(input, inputNb));
    }
}

void
deactivateNode(const NodePtr& node)
{
    if (node && node->isActivated()) {
        node->deactivate(NodesList(), true, false, true, false, true);
    }
}

void
activateNode(const NodePtr& node)
{
    if (node && !node->isActivated()) {
        node->activate(NodesList(), true, true);
    }
}

void
destroyIfDeactivated(const NodeWPtr& weak)
{
    const NodePtr node = weak.lock();

    if (node && !node->isActivated()) {
        node->destroyNode(false, false);
    }
}

const std::vector<PyroQuickSetupInfo>&
buildInfos()
{
    static const std::vector<PyroQuickSetupInfo> infos = {
        { ePyroQuickSetupNone, "none", QT_TRANSLATE_NOOP("PyroSolver", "None"),
          QT_TRANSLATE_NOOP("PyroSolver", "Leaves every parameter as it is.") },
        { ePyroQuickSetupInitializeSources, "initializeSources", QT_TRANSLATE_NOOP("PyroSolver", "Initialize Sources"),
          QT_TRANSLATE_NOOP("PyroSolver", "Adds a Pyro Source and a Volume Rasterize Attributes node that make source volumes for Volumes For Sourcing.") },
        { ePyroQuickSetupInitializeSmoke, "initializeSmoke", QT_TRANSLATE_NOOP("PyroSolver", "Initialize Smoke"),
          QT_TRANSLATE_NOOP("PyroSolver", "Sources density, and turns the flame field off.") },
        { ePyroQuickSetupInitializeFire, "initializeFire", QT_TRANSLATE_NOOP("PyroSolver", "Initialize Fire"),
          QT_TRANSLATE_NOOP("PyroSolver", "Sources flame and temperature, with the flame field on and exported.") },
        { ePyroQuickSetupInitializeExplosion, "initializeExplosion", QT_TRANSLATE_NOOP("PyroSolver", "Initialize Explosion"),
          QT_TRANSLATE_NOOP("PyroSolver", "Sources flame and temperature, exports flame, and has the burning flame add expansion and emit temperature and density.") },
        { ePyroQuickSetupAddColorSource, "addColorSource", QT_TRANSLATE_NOOP("PyroSolver", "Add Color Source"),
          QT_TRANSLATE_NOOP("PyroSolver", "Adds sources for colour and its alpha, and turns the Cd and alpha fields on and exports them.") },
        { ePyroQuickSetupReferenceBound, "referenceBound", QT_TRANSLATE_NOOP("PyroSolver", "Reference Bound"),
          QT_TRANSLATE_NOOP("PyroSolver", "Adds a volume from geometry that keeps the tiles it covers simulated.") },
        { ePyroQuickSetupSetupSdfCollision, "setupSdfCollision", QT_TRANSLATE_NOOP("PyroSolver", "Setup SDF Collision"),
          QT_TRANSLATE_NOOP("PyroSolver", "Adds a node that turns geometry into a distance volume for Volumes Or Geometry For Collision, and collides with it.") },
        { ePyroQuickSetupCreatePyroLook, "createPyroLook", QT_TRANSLATE_NOOP("PyroSolver", "Create Pyro Look"),
          QT_TRANSLATE_NOOP("PyroSolver", "Adds a Pyro Bake Volume node after the solver, set up for smoke or fire.") },
        { ePyroQuickSetupCreateLights, "createLights", QT_TRANSLATE_NOOP("PyroSolver", "Create Lights"),
          QT_TRANSLATE_NOOP("PyroSolver", "Adds a key light and a fill light, merged into one scene.") },
        { ePyroQuickSetupCreateLightsCameras, "createLightsCameras", QT_TRANSLATE_NOOP("PyroSolver", "Create Lights/Cameras"),
          QT_TRANSLATE_NOOP("PyroSolver", "Adds a key light, a fill light and a camera, merged into one scene.") },
        { ePyroQuickSetupCreateRenderStage, "createRenderStage", QT_TRANSLATE_NOOP("PyroSolver", "Create Render Stage"),
          QT_TRANSLATE_NOOP("PyroSolver", "Builds the volumes, lights and camera into a scene and adds a USD Render node to draw it.") },
        { ePyroQuickSetupSharpenVolume, "sharpenVolume", QT_TRANSLATE_NOOP("PyroSolver", "Sharpen Volume"),
          QT_TRANSLATE_NOOP("PyroSolver", "Turns Sharpening on and adds a Pyro Post-Process node after the solver.") },
        { ePyroQuickSetupCacheSimulation, "cacheSimulation", QT_TRANSLATE_NOOP("PyroSolver", "Cache Simulation"),
          QT_TRANSLATE_NOOP("PyroSolver", "Keeps every solved frame and adds a Geo File Cache node after the solver to write them to disk.") },
    };

    return infos;
}

const std::vector<PyroQuickSetupInfo>&
buildBakeInfos()
{
    const std::vector<PyroQuickSetupInfo>& solverInfos = buildInfos();
    static const std::vector<PyroQuickSetupInfo> infos = {
        solverInfos[ePyroQuickSetupNone],
        { ePyroQuickSetupCreateMaterial, "createMaterial", QT_TRANSLATE_NOOP("PyroBakeVolume", "Create Material"),
          QT_TRANSLATE_NOOP("PyroBakeVolume", "Adds a USD Volume Material, feeds it to the GeoToUSD node after this one (adding one when there is none) and sets Assign Material and Material Path to bind it.") },
        { ePyroQuickSetupBreakMaterialReferences, "breakMaterialReferences", QT_TRANSLATE_NOOP("PyroBakeVolume", "Break Material References"),
          QT_TRANSLATE_NOOP("PyroBakeVolume", "Clears Material Path, so that no material is bound to the volumes. The material nodes stay.") },
        solverInfos[ePyroQuickSetupCreateLights],
        solverInfos[ePyroQuickSetupCreateLightsCameras],
        solverInfos[ePyroQuickSetupCreateRenderStage],
        { ePyroQuickSetupSharpenVolume, "sharpenVolume", QT_TRANSLATE_NOOP("PyroBakeVolume", "Sharpen Volume"),
          QT_TRANSLATE_NOOP("PyroBakeVolume", "Adds a Pyro Post-Process node after this one, and turns Sharpening on in the Pyro Solver feeding it.") },
        { ePyroQuickSetupCacheSimulation, "cacheSimulation", QT_TRANSLATE_NOOP("PyroBakeVolume", "Cache Simulation"),
          QT_TRANSLATE_NOOP("PyroBakeVolume", "Adds a Geo File Cache node after this one to write its volumes to disk, and has the Pyro Solver feeding it keep every solved frame.") },
    };

    return infos;
}

const PyroQuickSetupInfo*
infoOf(PyroQuickSetupEnum setup)
{
    const std::vector<PyroQuickSetupInfo>& solverInfos = buildInfos();
    if ((setup > ePyroQuickSetupNone) && (setup < ePyroQuickSetupCount)) {
        return &solverInfos[(std::size_t)setup];
    }
    const std::vector<PyroQuickSetupInfo>& bakeInfos = buildBakeInfos();
    for (std::size_t i = 0; i < bakeInfos.size(); ++i) {
        if (bakeInfos[i].setup == setup) {
            return &bakeInfos[i];
        }
    }

    return nullptr;
}

bool
isBakeOnly(PyroQuickSetupEnum setup)
{
    return (setup == ePyroQuickSetupCreateMaterial) || (setup == ePyroQuickSetupBreakMaterialReferences);
}

bool
isBakeSetup(PyroQuickSetupEnum setup)
{
    switch (setup) {
    case ePyroQuickSetupCreateMaterial:
    case ePyroQuickSetupBreakMaterialReferences:
    case ePyroQuickSetupCreateLights:
    case ePyroQuickSetupCreateLightsCameras:
    case ePyroQuickSetupCreateRenderStage:
    case ePyroQuickSetupSharpenVolume:
    case ePyroQuickSetupCacheSimulation:
        return true;
    default:
        return false;
    }
}

std::shared_ptr<PyroSolver>
solverOf(const NodePtr& node)
{
    return node ? std::dynamic_pointer_cast<PyroSolver>(node->getEffectInstance()) : std::shared_ptr<PyroSolver>();
}

} // anonymous namespace

const std::vector<PyroQuickSetupInfo>&
pyroQuickSetupInfos()
{
    return buildInfos();
}

const std::vector<PyroQuickSetupInfo>&
pyroBakeQuickSetupInfos()
{
    return buildBakeInfos();
}

struct PyroQuickSetupCommand::Implementation {
    PyroQuickSetupEnum setup = ePyroQuickSetupNone;
    NodePtr solver;
    NodePtr bake;
    NodeCollectionPtr group;
    bool created = false;
    bool done = false;
    std::vector<NodeWPtr> nodes;
    std::vector<EdgeChange> edges;
    std::vector<KnobEdit> edits;
    double x = 0.;
    double y = 0.;

    NodePtr make(const char* pluginId,
                 double dx,
                 double dy)
    {
        const AppInstancePtr app = group ? group->getApplication() : AppInstancePtr();
        if (!app) {
            return NodePtr();
        }
        CreateNodeArgs args(pluginId, group);
        args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, x + dx, 0);
        args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, y + dy, 1);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropSilent, true);
        const NodePtr node = app->createNode(args);
        if (node) {
            nodes.push_back(node);
        }

        return node;
    }

    void link(const NodePtr& node,
              int inputNb,
              const NodePtr& source)
    {
        EdgeChange change;
        change.node = node;
        change.inputNb = inputNb;
        change.before = node->getGuiInput(inputNb);
        change.after = source;
        edges.push_back(change);
        setGuiInput(node, inputNb, source);
    }

    template <typename KNOB, typename VALUE>
    void init(const NodePtr& node,
              const char* name,
              const VALUE& value)
    {
        const std::shared_ptr<KNOB> knob = std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
        if (knob) {
            ignore_result(knob->setValue(value));
        }
    }

    void initChoice(const NodePtr& node,
                    const char* name,
                    const char* id)
    {
        const KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));
        if (knob) {
            ignore_result(knob->setValueFromID(id, 0));
        }
    }

    // A change to an existing node, which undo() takes back.
    template <typename KNOB, typename VALUE>
    void edit(const NodePtr& node,
              const char* name,
              const VALUE& value)
    {
        const std::shared_ptr<KNOB> knob = std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
        if (!knob) {
            return;
        }
        const VALUE before = knob->getValue();
        if (before == value) {
            return;
        }
        const std::weak_ptr<KNOB> weak = knob;
        KnobEdit e;
        e.apply = [weak, value]() {
            if (const std::shared_ptr<KNOB> k = weak.lock()) {
                ignore_result(k->setValue(value));
            }
        };
        e.revert = [weak, before]() {
            if (const std::shared_ptr<KNOB> k = weak.lock()) {
                ignore_result(k->setValue(before));
            }
        };
        edits.push_back(e);
        e.apply();
    }

    void editSources(const std::vector<PyroQuickSource>& entries)
    {
        const std::shared_ptr<PyroSolver> effect = solverOf(solver);
        if (!effect) {
            return;
        }
        const std::vector<PyroQuickSource> before = effect->getSourceEntries();
        if (before == entries) {
            return;
        }
        const NodeWPtr weak = solver;
        const auto setter = [weak](const std::vector<PyroQuickSource>& list) {
            if (const std::shared_ptr<PyroSolver> s = solverOf(weak.lock())) {
                s->setSourceEntries(list);
            }
        };
        KnobEdit e;
        e.apply = [setter, entries]() {
            setter(entries);
        };
        e.revert = [setter, before]() {
            setter(before);
        };
        edits.push_back(e);
        e.apply();
    }

    void appendSources(const std::vector<PyroQuickSource>& added)
    {
        const std::shared_ptr<PyroSolver> effect = solverOf(solver);
        if (!effect) {
            return;
        }
        std::vector<PyroQuickSource> list = effect->getSourceEntries();
        for (std::size_t i = 0; i < added.size(); ++i) {
            if (std::find(list.begin(), list.end(), added[i]) == list.end()) {
                list.push_back(added[i]);
            }
        }
        editSources(list);
    }

    // Turns on, or appends, the Export Fields entries of @p fields, so the nodes downstream of
    // the solver receive the fields the setup makes it create.
    void exportFields(const std::vector<std::string>& fields)
    {
        const std::shared_ptr<PyroSolver> effect = solverOf(solver);
        if (!effect) {
            return;
        }
        const std::vector<PyroQuickExport> before = effect->getExportEntries();
        std::vector<PyroQuickExport> entries = before;
        for (const std::string& field : fields) {
            const auto found = std::find_if(entries.begin(), entries.end(), [&field](const PyroQuickExport& entry) {
                return entry.field == field;
            });
            if (found != entries.end()) {
                found->enabled = true;
                continue;
            }
            PyroQuickExport added;
            added.field = field;
            added.visualization = (int)ePyroExportVisualizationInvisible;
            entries.push_back(added);
        }
        if (entries == before) {
            return;
        }
        const NodeWPtr weak = solver;
        const auto setter = [weak](const std::vector<PyroQuickExport>& list) {
            if (const std::shared_ptr<PyroSolver> s = solverOf(weak.lock())) {
                s->setExportEntries(list);
            }
        };
        KnobEdit e;
        e.apply = [setter, entries]() {
            setter(entries);
        };
        e.revert = [setter, before]() {
            setter(before);
        };
        edits.push_back(e);
        e.apply();
    }

    double solverDouble(const char* name,
                        double fallback) const
    {
        const KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(solver->getKnobByName(name));

        return knob ? knob->getValue() : fallback;
    }

    bool solverBool(const char* name) const
    {
        const KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(solver->getKnobByName(name));

        return knob && knob->getValue();
    }

    // A node that reads the solver's output as its first input, or null.
    NodePtr outputOfType(const char* pluginId) const
    {
        const NodePtr anchor = bake ? bake : solver;
        const NodesWList& outputs = anchor->getGuiOutputs();

        for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
            const NodePtr output = it->lock();
            if (output && output->isActivated() && (output->getPluginID() == pluginId) && (output->getGuiInput(0) == anchor)) {
                return output;
            }
        }

        return NodePtr();
    }

    // Feeds @p node into the solver's input, merged with what already feeds it.
    bool feed(int inputNb,
              const NodePtr& node)
    {
        const NodePtr current = solver->getGuiInput(inputNb);

        if (!current) {
            link(solver, inputNb, node);

            return true;
        }
        const NodePtr merge = make(PLUGINID_NATRON_GEOMERGE, -kSideStep, -kRowStep * (inputNb == 0 ? 1. : 0.5));
        if (!merge) {
            return false;
        }
        link(merge, 0, current);
        link(merge, 1, node);
        link(solver, inputNb, merge);

        return true;
    }

    // A sphere emitter on the PyroSource's Source input, so the setup solves from an empty graph;
    // the PyroSource refuses to evaluate with nothing connected there.
    bool emitter(const NodePtr& source,
                 double dx,
                 double radius)
    {
        const NodePtr sphere = make(PLUGINID_NATRON_GEOPRIMITIVE, dx - kSideStep, -2. * kRowStep);
        if (!sphere) {
            return false;
        }
        initChoice(sphere, kGeoPrimitiveParamType, "sphere");
        init<KnobDouble>(sphere, kGeoPrimitiveParamSphereRadius, radius);
        link(source, 0, sphere);

        return true;
    }

    // PyroSource (fed by a sphere emitter) into Volume Rasterize Attributes, ready to feed the
    // solver; null when a node could not be created.
    NodePtr sourceChain(PyroSourceInitializeEnum preset,
                        double dx,
                        double emitterRadius)
    {
        const double voxelSize = solverDouble(kPyroSolverParamVoxelSize, 0.1);
        const NodePtr source = make(PLUGINID_NATRON_PYROSOURCE, dx, -2. * kRowStep);
        const NodePtr rasterize = make(PLUGINID_NATRON_VOLUMERASTERIZEATTRIBUTES, dx, -kRowStep);
        if (!source || !rasterize || !emitter(source, dx, std::max(emitterRadius, kMinimumEmitterVoxels * voxelSize))) {
            return NodePtr();
        }
        initChoice(source, kPyroSourceParamInitialize, sourcePresetId(preset));
        // The rasterizer only splats the attributes it names, so it must name every one the preset
        // writes or the solver finds no volume to source from.
        std::string names;
        for (const PyroSourceAttribute& attribute : pyroSourcePresetAttributes(preset)) {
            names += (names.empty() ? "" : " ") + attribute.name;
        }
        init<KnobString>(rasterize, kVolumeRasterizeParamAttributes, names);
        init<KnobString>(rasterize, kVolumeRasterizeParamVisibleVolumes, names);
        init<KnobDouble>(rasterize, kVolumeRasterizeParamVoxelSize, voxelSize);
        link(rasterize, 0, source);

        return rasterize;
    }

    bool initializeSources(PyroSourceInitializeEnum preset,
                           double emitterRadius)
    {
        const NodePtr chain = sourceChain(preset, -2. * kSideStep, emitterRadius);

        return chain && feed(0, chain);
    }

    bool volumeFromGeometry(int solverInput,
                            bool distance,
                            const char* name)
    {
        const NodePtr node = make(PLUGINID_NATRON_VDBFROMPOLYGONS, (solverInput == 0 ? -1. : 1.) * 2. * kSideStep, -kRowStep);
        if (!node) {
            return false;
        }
        double voxelSize = solverDouble(kPyroSolverParamVoxelSize, 0.1);
        if (distance) {
            const double collisionVoxelSize = solverDouble(kPyroSolverParamCollisionVoxelSize, 0.);
            voxelSize = collisionVoxelSize > 0. ? collisionVoxelSize : voxelSize;
        }
        init<KnobBool>(node, kVDBFromPolygonsParamDistanceVDB, distance);
        init<KnobBool>(node, kVDBFromPolygonsParamFogVDB, !distance);
        init<KnobString>(node, distance ? kVDBFromPolygonsParamDistanceName : kVDBFromPolygonsParamFogName, std::string(name));
        init<KnobBool>(node, kVDBFromPolygonsParamUseVoxelCount, false);
        init<KnobDouble>(node, kVDBFromPolygonsParamVoxelSize, voxelSize);

        return feed(solverInput, node);
    }

    NodePtr lookNode()
    {
        if (bake) {
            return bake;
        }
        NodePtr look = outputOfType(PLUGINID_NATRON_PYROBAKEVOLUME);
        if (look) {
            return look;
        }
        look = make(PLUGINID_NATRON_PYROBAKEVOLUME, 0., kRowStep);
        if (!look) {
            return NodePtr();
        }
        const bool fire = solverBool(kPyroSolverParamCreateFlameField);
        initChoice(look, kPyroBakeParamInitialize, fire ? "fire" : "smoke");
        link(look, 0, solver);
        if (fire) {
            exportFields({ kPyroFlameField });
        }

        return look;
    }

    // Backs @p cam along +Z, looking down -Z, until the solver's Size and Center box fits the
    // narrower of its apertures.
    void frameSolverBox(const NodePtr& cam)
    {
        if (!solver) {
            return;
        }
        const KnobDoublePtr size = std::dynamic_pointer_cast<KnobDouble>(solver->getKnobByName(kPyroSolverParamSize));
        const KnobDoublePtr center = std::dynamic_pointer_cast<KnobDouble>(solver->getKnobByName(kPyroSolverParamCenter));
        const KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(cam->getKnobByName(kSceneParamTranslate));
        const KnobDoublePtr focal = std::dynamic_pointer_cast<KnobDouble>(cam->getKnobByName(kUSDCameraParamFocalLength));
        const KnobDoublePtr horizontal = std::dynamic_pointer_cast<KnobDouble>(cam->getKnobByName(kUSDCameraParamHorizontalAperture));
        const KnobDoublePtr vertical = std::dynamic_pointer_cast<KnobDouble>(cam->getKnobByName(kUSDCameraParamVerticalAperture));
        if (!size || !center || !translate || !focal || !horizontal || !vertical) {
            return;
        }
        const double aperture = std::min(horizontal->getValue(), vertical->getValue());
        if (!(aperture > 0.) || !(focal->getValue() > 0.)) {
            return;
        }
        const double halfExtent = 0.5 * std::max(size->getValue(0), size->getValue(1));
        const double distance = 0.5 * size->getValue(2) + kFramingMargin * halfExtent * focal->getValue() / (0.5 * aperture);
        ignore_result(translate->setValue(center->getValue(0), ViewSpec::all(), 0));
        ignore_result(translate->setValue(center->getValue(1), ViewSpec::all(), 1));
        ignore_result(translate->setValue(center->getValue(2) + distance, ViewSpec::all(), 2));
    }

    // The key and fill lights, and a camera when asked, merged into one scene; null when a node
    // could not be created.
    NodePtr stage(bool camera,
                  const NodePtr& volumes,
                  double dy)
    {
        const NodePtr key = make(PLUGINID_NATRON_USDLIGHT, kSideStep, dy);
        const NodePtr fill = make(PLUGINID_NATRON_USDLIGHT, 2. * kSideStep, dy);
        const NodePtr cam = camera ? make(PLUGINID_NATRON_USDCAMERA, 3. * kSideStep, dy) : NodePtr();
        const NodePtr merge = make(PLUGINID_NATRON_USDMERGE, kSideStep, dy + kRowStep);
        if (!key || !fill || !merge || (camera && !cam)) {
            return NodePtr();
        }
        initChoice(key, kUSDLightParamType, "distant");
        initChoice(fill, kUSDLightParamType, "dome");
        init<KnobDouble>(fill, kUSDLightParamIntensity, kFillLightIntensity);
        int input = 0;
        if (volumes) {
            link(merge, input++, volumes);
        }
        link(merge, input++, key);
        link(merge, input++, fill);
        if (cam) {
            link(merge, input++, cam);
            frameSolverBox(cam);
        }

        return merge;
    }

    bool postProcess()
    {
        const NodePtr post = make(PLUGINID_NATRON_PYROPOSTPROCESS, kSideStep, kRowStep);
        if (!post) {
            return false;
        }
        link(post, 0, bake ? bake : solver);
        if (solver) {
            edit<KnobDouble>(solver, kPyroSolverParamSharpening, kSharpeningAmount);
        }

        return true;
    }

    bool cache()
    {
        const NodePtr file = make(PLUGINID_NATRON_GEOFILECACHE, -kSideStep, kRowStep);
        if (!file) {
            return false;
        }
        link(file, 0, bake ? bake : solver);
        if (solver) {
            edit<KnobBool>(solver, kPyroSolverParamCacheSimulation, true);
        }

        return true;
    }

    bool renderStage()
    {
        // The look sits one row below a solver, so a bake anchor leaves that row out.
        const double shift = bake ? -kRowStep : 0.;
        const NodePtr look = lookNode();
        const NodePtr toUsd = make(PLUGINID_NATRON_GEOTOUSD, 0., 2. * kRowStep + shift);
        if (!look || !toUsd) {
            return false;
        }
        link(toUsd, 0, look);
        const NodePtr merge = stage(true, toUsd, 3. * kRowStep + shift);
        const NodePtr render = merge ? make(PLUGINID_NATRON_USDRENDER, kSideStep, 5. * kRowStep + shift) : NodePtr();
        if (!render) {
            return false;
        }
        link(render, 0, merge);

        return true;
    }

    bool createMaterial()
    {
        const NodePtr material = make(PLUGINID_NATRON_USDVOLUMEMATERIAL, -kSideStep, 2. * kRowStep);
        if (!material) {
            return false;
        }
        const KnobStringPtr primPath = std::dynamic_pointer_cast<KnobString>(material->getKnobByName(kSceneParamPrimPath));
        const std::string path = primPath ? primPath->getValue() : std::string();
        if (path.empty()) {
            return false;
        }
        const NodePtr existing = outputOfType(PLUGINID_NATRON_GEOTOUSD);
        if (existing) {
            const NodePtr scene = existing->getGuiInput(1);
            if (!scene) {
                link(existing, 1, material);
            } else {
                const NodePtr merge = make(PLUGINID_NATRON_USDMERGE, -kSideStep, 3. * kRowStep);
                if (!merge) {
                    return false;
                }
                link(merge, 0, scene);
                link(merge, 1, material);
                link(existing, 1, merge);
            }
        } else {
            const NodePtr toUsd = make(PLUGINID_NATRON_GEOTOUSD, 0., kRowStep);
            if (!toUsd) {
                return false;
            }
            link(toUsd, 0, bake);
            link(toUsd, 1, material);
        }
        edit<KnobBool>(bake, kPyroBakeParamAssignMaterial, true);
        edit<KnobString>(bake, kPyroBakeParamMaterialPath, path);

        return true;
    }

    bool build()
    {
        if (!solver && !bake) {
            solver = make(PLUGINID_NATRON_PYROSOLVER, 0., 0.);
            if (!solver) {
                return false;
            }
        }
        (bake ? bake : solver)->getPosition(&x, &y);
        const std::vector<PyroQuickSource> density = { { kPyroDensityField, kPyroDensityField, (int)PyroSourceOperation::eMaximum, (int)PyroSourceRank::eScalar } };
        const std::vector<PyroQuickSource> fire = {
            { kPyroFlameField, kPyroFlameField, (int)PyroSourceOperation::eMaximum, (int)PyroSourceRank::eScalar },
            { kPyroTemperatureField, kPyroTemperatureField, (int)PyroSourceOperation::eMaximum, (int)PyroSourceRank::eScalar },
        };
        const std::vector<PyroQuickSource> color = {
            { kPyroColorField, kPyroColorField, (int)PyroSourceOperation::eCopy, (int)PyroSourceRank::eVector },
            { "Alpha", kPyroAlphaField, (int)PyroSourceOperation::eMaximum, (int)PyroSourceRank::eScalar },
        };

        switch (setup) {
        case ePyroQuickSetupInitializeSources:
            return initializeSources(ePyroSourceInitializeSmoke, kEmitterRadius);
        case ePyroQuickSetupInitializeSmoke:
            if (!initializeSources(ePyroSourceInitializeSmoke, kEmitterRadius)) {
                return false;
            }
            editSources(density);
            edit<KnobBool>(solver, kPyroSolverParamCreateFlameField, false);

            return true;
        case ePyroQuickSetupInitializeFire:
        case ePyroQuickSetupInitializeExplosion:
            if (!initializeSources(ePyroSourceInitializeFire, setup == ePyroQuickSetupInitializeExplosion ? kExplosionEmitterRadius : kEmitterRadius)) {
                return false;
            }
            editSources(fire);
            edit<KnobBool>(solver, kPyroSolverParamCreateFlameField, true);
            exportFields({ kPyroFlameField });
            if (setup == ePyroQuickSetupInitializeExplosion) {
                edit<KnobBool>(solver, kPyroSolverParamAddExpansion, true);
                edit<KnobBool>(solver, kPyroSolverParamEmitTemperatureFromFlame, true);
                edit<KnobBool>(solver, kPyroSolverParamEmitDensityFromFlame, true);
            }

            return true;
        case ePyroQuickSetupAddColorSource: {
            const NodePtr chain = sourceChain(ePyroSourceInitializeColor, -2. * kSideStep, kEmitterRadius);
            if (!chain || !feed(0, chain)) {
                return false;
            }
            appendSources(color);
            edit<KnobBool>(solver, kPyroSolverParamCreateCdAndAlphaFields, true);
            exportFields({ kPyroColorField, kPyroAlphaField });

            return true;
        }
        case ePyroQuickSetupReferenceBound: {
            if (!volumeFromGeometry(0, false, kBoundFieldName)) {
                return false;
            }
            // Extra Fields only names fields the simulation already has, so the bound volume is
            // sourced into a field of its own first.
            appendSources({ { kBoundFieldName, kBoundFieldName, (int)PyroSourceOperation::eCopy, (int)PyroSourceRank::eScalar } });
            const KnobStringPtr extra = std::dynamic_pointer_cast<KnobString>(solver->getKnobByName(kPyroSolverParamExtraFields));
            if (extra) {
                const std::string current = extra->getValue();
                const bool present = (" " + current + " ").find(std::string(" ") + kBoundFieldName + " ") != std::string::npos;
                if (!present) {
                    edit<KnobString>(solver, kPyroSolverParamExtraFields, current.empty() ? std::string(kBoundFieldName) : current + " " + kBoundFieldName);
                }
            }

            return true;
        }
        case ePyroQuickSetupSetupSdfCollision:
            if (!volumeFromGeometry(1, true, kSdfColliderName)) {
                return false;
            }
            edit<KnobChoice>(solver, kPyroSolverParamCollisionType, (int)PyroCollisionType::eSource);

            return true;
        case ePyroQuickSetupCreatePyroLook:
            return lookNode() != nullptr;
        case ePyroQuickSetupCreateLights:
            return stage(false, NodePtr(), 0.) != nullptr;
        case ePyroQuickSetupCreateLightsCameras:
            return stage(true, NodePtr(), 0.) != nullptr;
        case ePyroQuickSetupCreateRenderStage:
            return renderStage();
        case ePyroQuickSetupSharpenVolume:
            return postProcess();
        case ePyroQuickSetupCacheSimulation:
            return cache();
        case ePyroQuickSetupCreateMaterial:
            return createMaterial();
        case ePyroQuickSetupBreakMaterialReferences:
            edit<KnobString>(bake, kPyroBakeParamMaterialPath, std::string());

            return true;
        case ePyroQuickSetupNone:
        case ePyroQuickSetupCount:
        case ePyroQuickSetupEnd:
            break;
        }

        return false;
    }

    void applyEdges()
    {
        for (std::size_t i = 0; i < edges.size(); ++i) {
            const NodePtr node = edges[i].node.lock();
            if (node) {
                setGuiInput(node, edges[i].inputNb, edges[i].after.lock());
            }
        }
    }

    void revertEdges()
    {
        for (std::size_t i = edges.size(); i > 0; --i) {
            const EdgeChange& change = edges[i - 1];
            const NodePtr node = change.node.lock();
            if (node) {
                setGuiInput(node, change.inputNb, change.before.lock());
            }
        }
    }

    void revertEdits()
    {
        for (std::size_t i = edits.size(); i > 0; --i) {
            edits[i - 1].revert();
        }
    }

    void setNodesActive(bool active)
    {
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            if (active) {
                activateNode(nodes[i].lock());
            } else {
                deactivateNode(nodes[i].lock());
            }
        }
    }
};

PyroQuickSetupCommand::PyroQuickSetupCommand(PyroQuickSetupEnum setup,
                                             const NodePtr& solver,
                                             const NodeCollectionPtr& group)
    : UndoCommand("Quick Setup")
    , _imp(new Implementation)
{
    _imp->setup = setup;
    if (solver && (solver->getPluginID() == PLUGINID_NATRON_PYROBAKEVOLUME)) {
        _imp->bake = solver;
        const NodePtr upstream = solver->getGuiInput(0);
        if (upstream && (upstream->getPluginID() == PLUGINID_NATRON_PYROSOLVER)) {
            _imp->solver = upstream;
        }
    } else {
        _imp->solver = solver;
    }
    _imp->group = (solver && solver->getGroup()) ? solver->getGroup() : group;
    if (const PyroQuickSetupInfo* info = infoOf(setup)) {
        setText(std::string("Quick Setup ") + info->label);
    }
}

std::shared_ptr<PyroQuickSetupCommand>
PyroQuickSetupCommand::create(PyroQuickSetupEnum setup,
                              const NodePtr& solver,
                              const NodeCollectionPtr& group,
                              std::string* error)
{
    if ((setup <= ePyroQuickSetupNone) || (setup >= ePyroQuickSetupEnd) || (setup == ePyroQuickSetupCount)) {
        if (error) {
            *error = "Unknown quick setup.";
        }

        return std::shared_ptr<PyroQuickSetupCommand>();
    }
    const bool bakeAnchor = solver && (solver->getPluginID() == PLUGINID_NATRON_PYROBAKEVOLUME);
    if (solver && !bakeAnchor && (solver->getPluginID() != PLUGINID_NATRON_PYROSOLVER)) {
        if (error) {
            *error = "The selected node is not a PyroSolver or a PyroBakeVolume.";
        }

        return std::shared_ptr<PyroQuickSetupCommand>();
    }
    if (bakeAnchor && !isBakeSetup(setup)) {
        if (error) {
            *error = "This quick setup needs a PyroSolver.";
        }

        return std::shared_ptr<PyroQuickSetupCommand>();
    }
    if (isBakeOnly(setup) && !bakeAnchor) {
        if (error) {
            *error = "This quick setup needs a PyroBakeVolume.";
        }

        return std::shared_ptr<PyroQuickSetupCommand>();
    }
    if (!solver && !group) {
        if (error) {
            *error = "There is no PyroSolver and no node graph to create one in.";
        }

        return std::shared_ptr<PyroQuickSetupCommand>();
    }

    return std::make_shared<PyroQuickSetupCommand>(setup, solver, group);
}

PyroQuickSetupCommand::~PyroQuickSetupCommand()
{
    if (!_imp->done) {
        for (std::size_t i = 0; i < _imp->nodes.size(); ++i) {
            destroyIfDeactivated(_imp->nodes[i]);
        }
    }
}

void
PyroQuickSetupCommand::redo()
{
    if (_imp->done) {
        return;
    }
    if (!_imp->created) {
        _imp->created = true;
        if (_imp->build()) {
            _imp->done = true;
        } else {
            _imp->revertEdits();
            _imp->revertEdges();
            _imp->setNodesActive(false);
        }

        return;
    }
    _imp->setNodesActive(true);
    _imp->applyEdges();
    for (std::size_t i = 0; i < _imp->edits.size(); ++i) {
        _imp->edits[i].apply();
    }
    _imp->done = true;
}

void
PyroQuickSetupCommand::undo()
{
    if (!_imp->done) {
        return;
    }
    _imp->revertEdits();
    _imp->revertEdges();
    _imp->setNodesActive(false);
    _imp->done = false;
}

NodePtr
PyroQuickSetupCommand::getSolver() const
{
    return _imp->solver;
}

NodesList
PyroQuickSetupCommand::getCreatedNodes() const
{
    NodesList ret;

    for (std::size_t i = 0; i < _imp->nodes.size(); ++i) {
        const NodePtr node = _imp->nodes[i].lock();
        if (node) {
            ret.push_back(node);
        }
    }

    return ret;
}

NATRON_NAMESPACE_EXIT
