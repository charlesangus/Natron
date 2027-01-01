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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxCyclesBackend_h
#define Engine_Nodes_Scene_Mtlx_MtlxCyclesBackend_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>

#include "Engine/Nodes/Scene/Mtlx/MtlxBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxNetwork.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The name Cycles' render delegate reports (its plug-in's displayName), which the backend is
 * registered under.
 **/
extern const char kMtlxCyclesRenderer[];

/**
 * @brief The Hydra material render context hdCycles reads before the universal one.
 **/
extern const char kMtlxCyclesContext[];

/**
 * @brief A new backend that translates MaterialX into native Cycles nodes: every node id is
 * "cycles_" followed by a Cycles node type, which hdCycles builds as that node. Socket and output
 * names are Cycles' own (case-insensitive in hdCycles). A material with a displacement terminal
 * gets the cycles:displacement_method config displacementMethod (bump, true or both) unless it
 * already sets one; true moves the geometry of a subdivided mesh, bump only tilts the shading.
 **/
std::shared_ptr<const MtlxBackend> mtlxCyclesBackend(const std::string& displacementMethod = "true");

/**
 * @brief mtlxCyclesBackend() without the direct surface shader entries, so every surface is inlined
 * to its pbrlib closures. Not registered; it stands in the tests for a surface with no mapping.
 **/
std::shared_ptr<const MtlxBackend> mtlxCyclesInliningBackend();

/**
 * @brief Registers mtlxCyclesBackend() with MtlxSceneIndex under kMtlxCyclesRenderer. Call before
 * MtlxSceneIndex::registerForRenderers().
 **/
void registerMtlxCyclesBackend();

/**
 * @brief Type bridging for expand hooks.
 *
 * Cycles has float, colour and vector sockets only, all vectors three wide. A MaterialX value
 * therefore travels as one connection (or constant) of its kind; vector2 is a vector with z = 0, and
 * vector4/color4 are the three-wide main part plus a separate float for the fourth component.
 * A 4-wide value leaves an expansion as one MaterialX output of two native connections, the
 * three-wide part and then the float (see mtlxCyclesOutput()), and an expansion reading it gets both
 * from mtlxCyclesInput().
 **/
enum class MtlxCyclesKind {
    Float,
    Vector2,
    Vector3,
    Colour3,
    Vector4,
    Colour4
};

/**
 * @brief A value in the native network: a connection, or constants when it is not connected.
 * constant holds every component, the fourth included for the 4-wide kinds. For those, connected
 * says whether the first three components come from connection and alphaConnected whether the fourth
 * comes from alphaConnection.
 **/
struct MtlxCyclesValue {
    MtlxCyclesKind kind = MtlxCyclesKind::Float;
    bool valid = false;
    bool connected = false;
    MtlxConnection connection;
    bool alphaConnected = false;
    MtlxConnection alphaConnection;
    float constant[4] = { 0.f, 0.f, 0.f, 0.f };
};

/**
 * @brief The number of MaterialX components of kind (1 to 4).
 **/
int mtlxCyclesComponentCount(MtlxCyclesKind kind);

/**
 * @brief The MaterialX type name of kind, for MtlxParameter::type.
 **/
const char* mtlxCyclesTypeName(MtlxCyclesKind kind);

MtlxCyclesValue mtlxCyclesConstant(MtlxCyclesKind kind, float a, float b = 0.f, float c = 0.f, float d = 0.f);

MtlxCyclesValue mtlxCyclesConnected(MtlxCyclesKind kind, const MtlxConnection& connection);

/**
 * @brief The expanded node's input, as a connection when it is connected and otherwise as the
 * constant its parameter holds (float, integer, boolean and 2-, 3- and 4-vectors are read). valid is
 * false when the input is missing, holds anything else, or is a connected 4-wide input that was not
 * fed by a split output (its fourth component then has no connection).
 **/
MtlxCyclesValue mtlxCyclesInput(const MtlxExpansion& expansion, const std::string& input, MtlxCyclesKind kind);

/**
 * @brief mtlxCyclesInput() read from node instead of the expanded node, for an expansion that takes
 * the inputs of a node it reads, such as a carrier upstream (see MtlxNode::foldedOnly).
 **/
MtlxCyclesValue mtlxCyclesInput(const MtlxNode& node, const std::string& input, MtlxCyclesKind kind);

/**
 * @brief value, or the constant it reads as when it is connected to a constant node. A nodegraph
 * that routes a control through a constant node then folds like a literal. 4-wide values are
 * returned as given.
 **/
MtlxCyclesValue mtlxCyclesFolded(const MtlxExpansion& expansion, const MtlxCyclesValue& value);

/**
 * @brief A native node of Cycles node type type (without the "cycles_" prefix).
 **/
MtlxNode mtlxCyclesNode(const std::string& type);

void mtlxCyclesSetEnum(MtlxNode& node, const std::string& socket, const std::string& value);

void mtlxCyclesSetFloat(MtlxNode& node, const std::string& socket, float value);

/**
 * @brief Sets socket of node from value: the connection when it is connected, otherwise the constant
 * as a float or a 3-vector. For the 4-wide kinds only the first three components are set.
 **/
void mtlxCyclesSet(MtlxNode& node, const std::string& socket, const MtlxCyclesValue& value);

/**
 * @brief Adds node to the expansion (named name()_suffix, or name() for an empty suffix the first
 * time) and returns the connection to its output.
 **/
MtlxConnection mtlxCyclesEmit(MtlxExpansion& expansion, const std::string& suffix, MtlxNode node, const std::string& output);

/**
 * @brief The components of value as floats, one separate node for the connected part. Constants
 * give constants.
 **/
bool mtlxCyclesComponents(MtlxExpansion& expansion, const std::string& suffix, const MtlxCyclesValue& value, MtlxCyclesValue out[4]);

/**
 * @brief Component index of value as a float.
 **/
MtlxCyclesValue mtlxCyclesComponent(MtlxExpansion& expansion, const std::string& suffix, const MtlxCyclesValue& value, int index);

/**
 * @brief A value of kind made of components, which are floats. Needs no node when all of them are
 * constants. For Float, components[0] is returned.
 **/
MtlxCyclesValue mtlxCyclesCombine(MtlxExpansion& expansion, const std::string& suffix, MtlxCyclesKind kind, const MtlxCyclesValue components[4]);

/**
 * @brief A float as a colour (value, value, value).
 **/
MtlxCyclesValue mtlxCyclesFloatToColour(MtlxExpansion& expansion, const std::string& suffix, const MtlxCyclesValue& value);

/**
 * @brief A float as a vector (value, value, value).
 **/
MtlxCyclesValue mtlxCyclesFloatToVector(MtlxExpansion& expansion, const std::string& suffix, const MtlxCyclesValue& value);

/**
 * @brief The components of value picked by pattern as a value of kind outKind. pattern has one
 * character per output component: x, y, z, w or r, g, b, a pick a component of value, 0 and 1 fill.
 * Its length must be the component count of outKind. Fails with an invalid value when it picks a
 * component value does not have.
 **/
MtlxCyclesValue mtlxCyclesSwizzle(MtlxExpansion& expansion, const std::string& suffix, const MtlxCyclesValue& value, const std::string& pattern, MtlxCyclesKind outKind);

/**
 * @brief The connection of value, with a value or colour node added for constants. Returns false
 * (after expansion.fail) for a 4-wide value, which is two connections.
 **/
bool mtlxCyclesConnection(MtlxExpansion& expansion, const std::string& suffix, const MtlxCyclesValue& value, MtlxConnection* connection);

/**
 * @brief Sets the expansion's output from value: one connection, or for a 4-wide value two (the
 * three-wide part, then the float), with a value or colour node added for each constant part. False
 * after expansion.fail when value is invalid.
 **/
bool mtlxCyclesOutput(MtlxExpansion& expansion, const std::string& output, const MtlxCyclesValue& value);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxCyclesBackend_h
