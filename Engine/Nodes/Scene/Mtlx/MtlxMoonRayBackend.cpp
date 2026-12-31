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

#include "MtlxMoonRayBackend.h"

#include <cstdlib>
#include <iterator>
#include <utility>
#include <vector>

#include <QDir>
#include <QString>
#include <QStringList>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXMOONRAYBACKEND_CPP_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/vt/value.h>
#ifdef NATRON_MTLXMOONRAYBACKEND_CPP_RESTORE_EMIT
#undef NATRON_MTLXMOONRAYBACKEND_CPP_RESTORE_EMIT
#define emit
#endif

#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayExpansions.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRaySurfaces.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayTerminals.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

const char kMtlxMoonRayRenderer[] = "Moonray";
const char kMtlxMoonRayContext[] = "moonray";
const char kMtlxMoonRayMaterial[] = "DwaBaseMaterial";

namespace {
// Their nodegraphs reduce to a pass-through, so inlining them would translate silently into the
// wrong look, and MoonRay maps cannot sample their neighbours to run them as they are.
const char* const kRejectedCategories[] = { "blur", "heighttonormal" };

// Shipped shaders that cannot stand for their nodedef, so the nodedef's own nodegraph is inlined
// where it has one. exp_vector4, range_color4 and remap_color4 reference attribute keys they do not
// define, so they fail to load. constant samples no boolean, and mcrt crashes on it. The mix variants
// with a per-channel mix all build as color3_color3, because MoonRay's variant ids have no entry for
// them, so the four-wide ones lose their fourth channel. The color4 colour-space transforms skip or
// transpose the matrix as their color3 forms do, which are expanded instead. range clamps after its
// gamma and never between outlow and outhigh, colorcorrect applies its steps in another order and
// with another lift, trianglewave has half MaterialX's period, tiledcircles staggers alternate rows
// along its own lattice, and tiledhexagons is inlined to match it, as MaterialX's nodegraph defines it.
const char* const kUnusableClasses[] = {
    "ND_adobergb_to_lin_rec709_color4",
    "ND_colorcorrect_color3",
    "ND_colorcorrect_color4",
    "ND_constant_boolean",
    "ND_exp_vector4",
    "ND_lin_adobergb_to_lin_rec709_color4",
    "ND_lin_displayp3_to_lin_rec709_color4",
    "ND_mix_color4_color4",
    "ND_mix_vector4_vector4",
    "ND_range_color3",
    "ND_range_color3FA",
    "ND_range_color4",
    "ND_range_color4FA",
    "ND_range_float",
    "ND_range_vector2",
    "ND_range_vector2FA",
    "ND_range_vector3",
    "ND_range_vector3FA",
    "ND_range_vector4",
    "ND_range_vector4FA",
    "ND_remap_color4",
    "ND_srgb_displayp3_to_lin_rec709_color4",
    "ND_tiledcircles_color3",
    "ND_tiledhexagons_color3",
    "ND_trianglewave_float",
};

MtlxParameter
parameter(VtValue value, const char* type)
{
    return MtlxParameter { std::move(value), type, std::string() };
}

bool
rejectedClass(const std::string& name)
{
    for (const char* category : kRejectedCategories) {
        const std::string prefix = std::string("ND_") + category + '_';
        if (name.compare(0, prefix.size(), prefix) == 0) {
            return true;
        }
    }
    for (const char* unusable : kUnusableClasses) {
        if (name == unusable) {
            return true;
        }
    }
    return false;
}

// MoonRay's closure shaders and its artistic_ior map need more than a pass-through: surface keeps
// its DwaBaseMaterial route over the lama lobes, so a closure network passed through would fail at
// its surface instead of naming the closure, and artistic_ior returns its ior unless the map's
// output attribute asks for the extinction, which an atomic mapping never sets.
bool
needsOwnTranslation(const std::string& name)
{
    if (name == "ND_artistic_ior") {
        return true;
    }
    const MaterialX::NodeDefPtr nodeDef = MtlxLibrary::standard().nodeDef(name);
    if (!nodeDef) {
        return false;
    }
    const std::string& type = nodeDef->getType();
    return type == "BSDF" || type == "EDF" || type == "VDF" || type == "surfaceshader";
}

// hdMoonray sets a shader's String attribute only from a string, and an asset path left on a file
// input renders as no file at all.
void
markFileInputs(const std::string& shaderClass, MtlxNodeMapping* mapping)
{
    const MaterialX::NodeDefPtr nodeDef = MtlxLibrary::standard().nodeDef(shaderClass);
    if (!nodeDef) {
        return;
    }
    for (const MaterialX::InputPtr& input : nodeDef->getActiveInputs()) {
        if (input->getType() == "filename") {
            mapping->inputs[input->getName()].assetAsString = true;
        }
    }
}

MtlxNetwork
fallbackNetwork()
{
    const GfVec3f colour = MtlxBackend::fallbackColour();
    MtlxNode node = mtlxMoonRayMaterialNode();
    node.parameters["show_diffuse"] = parameter(VtValue(false), "boolean");
    node.parameters["show_specular"] = parameter(VtValue(false), "boolean");
    node.parameters["show_emission"] = parameter(VtValue(true), "boolean");
    node.parameters["albedo"] = parameter(VtValue(GfVec3f(0.f)), "color3");
    node.parameters["emission"] = parameter(VtValue(colour), "color3");
    // A glowing volume that neither scatters nor attenuates, so a VDB shows the flat colour too.
    MtlxNode volume;
    volume.nodeDef = "BaseVolume";
    volume.category = "BaseVolume";
    volume.type = "volumeshader";
    volume.parameters["attenuation_intensity"] = parameter(VtValue(0.f), "float");
    volume.parameters["diffuse_color"] = parameter(VtValue(GfVec3f(0.f)), "color3");
    volume.parameters["emission_color"] = parameter(VtValue(colour), "color3");
    MtlxNetwork network;
    network.nodes["Fallback"] = std::move(node);
    network.nodes["FallbackVolume"] = std::move(volume);
    network.terminals["surface"] = MtlxConnection { "Fallback", "out" };
    network.terminals["volume"] = MtlxConnection { "FallbackVolume", "out" };
    return network;
}
} // anon namespace

std::set<std::string>
mtlxMoonRayUnusableClasses()
{
    return std::set<std::string>(std::begin(kUnusableClasses), std::end(kUnusableClasses));
}

std::set<std::string>
mtlxMoonRayShaderClasses(const std::string& searchPath)
{
    std::set<std::string> classes;
    const QStringList directories = QString::fromStdString(searchPath).split(QLatin1Char(':'), Qt::SkipEmptyParts);
    const QString suffix = QString::fromUtf8(".so");
    for (const QString& directory : directories) {
        const QStringList files = QDir(directory).entryList(QStringList(QString::fromUtf8("ND_*.so")), QDir::Files | QDir::Readable);
        for (const QString& file : files) {
            const std::string name = file.left(file.size() - suffix.size()).toStdString();
            if (!rejectedClass(name) && !needsOwnTranslation(name)) {
                classes.insert(name);
            }
        }
    }
    return classes;
}

const std::set<std::string>&
mtlxMoonRayInstalledShaderClasses()
{
    static const std::set<std::string> classes = []() {
        const char* path = std::getenv("RDL2_DSO_PATH");
        return mtlxMoonRayShaderClasses(path ? std::string(path) : std::string());
    }();
    return classes;
}

std::shared_ptr<const MtlxBackend>
mtlxMoonRayBackend(const std::set<std::string>& shaderClasses)
{
    std::shared_ptr<MtlxBackend> backend = std::make_shared<MtlxBackend>(kMtlxMoonRayContext);
    for (const std::string& shaderClass : shaderClasses) {
        MtlxNodeMapping atomic;
        atomic.target = shaderClass;
        markFileInputs(shaderClass, &atomic);
        backend->map(shaderClass, std::move(atomic));
    }
    for (const char* category : kRejectedCategories) {
        backend->reject(category);
    }
    // After the atomic classes, so a surface keeps its direct mapping even if a DSO shares its name.
    mapMtlxMoonRaySurfaces(*backend, shaderClasses);
    mapMtlxMoonRayTerminals(*backend);
    mapMtlxMoonRayExpansions(*backend, shaderClasses);
    backend->setPrunesUnusedNodes(true);
    backend->setTerminal(MtlxTerminal::Surface, "surface");
    backend->setFallback(fallbackNetwork());
    return backend;
}

void
registerMtlxMoonRayBackend()
{
    const std::shared_ptr<const MtlxBackend> backend = mtlxMoonRayBackend(mtlxMoonRayInstalledShaderClasses());
    MtlxSceneIndex::registerBackend(kMtlxMoonRayRenderer, [backend]() { return backend; });
}

NATRON_NAMESPACE_EXIT
