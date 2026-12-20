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

#ifndef Engine_Nodes_Network_PortTypes_h
#define Engine_Nodes_Network_PortTypes_h

#include "Global/Macros.h"

#include <string>
#include <utility>
#include <vector>

#include "Engine/Nodes/Network/PortDescriptor.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief An 8-bit sRGB colour. Plain data so Engine stays free of Gui types.
 **/
struct PortColor {
    unsigned char r = 255;
    unsigned char g = 255;
    unsigned char b = 255;

    bool operator==(const PortColor& other) const
    {
        return (r == other.r) && (g == other.g) && (b == other.b);
    }
};

enum class PortShape {
    Circle,
    Pill,
    Diamond,
};

/**
 * @brief How a port is drawn: the fill, the ring around it when it has one (custom types), and
 * the shape.
 **/
struct PortLook {
    PortColor fill;
    bool hasRing = false;
    PortColor ring;
    PortShape shape = PortShape::Circle;
};

/**
 * @brief The display colour of typeClass. Custom is white.
 **/
PortColor portTypeColor(PortTypeClass typeClass);

/**
 * @brief Array gives a pill, varying a diamond, otherwise a circle. An array that is also varying
 * is a diamond.
 **/
PortShape portShapeFor(bool array,
                       bool varying);

/**
 * @brief The ring colour of a custom type: a hue taken from a stable hash of typeName, so the same
 * name gets the same ring in every session.
 **/
PortColor customPortRingColor(const std::string& typeName);

/**
 * @brief The look of a port of the given class. type is the target's own type name, used for the
 * ring colour when typeClass is Custom.
 **/
PortLook portLookFor(PortTypeClass typeClass,
                     const std::string& type,
                     bool array,
                     bool varying);

PortLook portLookFor(const PortDescriptor& port);

/**
 * @brief Makes color the stripe colour drawn for target on the nodes and builders that list it,
 * replacing any it had.
 **/
void registerNetworkTargetColor(const std::string& target,
                                const PortColor& color);

/**
 * @brief Writes target's stripe colour to *color. False, leaving it untouched, when target has
 * none registered.
 **/
bool networkTargetColor(const std::string& target,
                        PortColor* color);

// Makes label the name target is shown by in menus, replacing any it had.
void registerNetworkTargetLabel(const std::string& target,
                                const std::string& label);

// The name target is shown by: its registered label, else target itself.
std::string networkTargetLabel(const std::string& target);

/**
 * @brief The implicit conversions a target allows between ports of different type classes. Ports
 * of the same type always connect, and so do ports of the same class other than custom and
 * string, whatever the target.
 **/
struct PortConversions {
    // (from, to): an output of class from may feed a port of class to.
    std::vector<std::pair<PortTypeClass, PortTypeClass>> classes;
    // (from, to): an output of type name from may feed a port of type name to. For types that
    // share the Custom class, which a class pair cannot tell apart.
    std::vector<std::pair<std::string, std::string>> types;
    // A texture output feeds any varying port: it evaluates to a value at every point.
    bool textureFeedsVarying = false;
};

/**
 * @brief Every conversion among float, int, vector3, normal, point and color, both ways.
 **/
std::vector<std::pair<PortTypeClass, PortTypeClass>> numericPortConversions();

/**
 * @brief Makes conversions the ones target allows, replacing any it had. A target with none
 * registered connects only the ports the class rules above allow.
 **/
void registerPortConversions(const std::string& target,
                             const PortConversions& conversions);

/**
 * @brief Whether output may feed input on target.
 **/
bool portConvertsOn(const std::string& target,
                    const OutputPortDescriptor& output,
                    const PortDescriptor& input);

/**
 * @brief Whether two target lists have a target in common.
 **/
bool portTargetsShared(const std::vector<std::string>& a,
                       const std::vector<std::string>& b);

/**
 * @brief The reason canConnectPorts() gives for nodes that share no target.
 **/
std::string portNoSharedTargetReason();

/**
 * @brief Whether output, of a node built for outputTargets, may feed input, of a node built for
 * inputTargets: the nodes must share a target, among output's own targets when it lists any,
 * and on at least one shared target output must convert to input. When it may not, *reason, if given, says why: "no shared target", or
 * "<output type> cannot feed <input type>".
 **/
bool canConnectPorts(const std::vector<std::string>& outputTargets,
                     const OutputPortDescriptor& output,
                     const std::vector<std::string>& inputTargets,
                     const PortDescriptor& input,
                     std::string* reason = nullptr);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_PortTypes_h
