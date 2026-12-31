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

#include "MtlxBackend.h"

#include <cctype>
#include <cstddef>
#include <iterator>
#include <utility>

NATRON_NAMESPACE_ENTER

std::string
mtlxUniqueName(const std::string& hint, std::set<std::string>& used)
{
    std::size_t start = 0;
    while (start < hint.size() && hint[start] == '/') {
        ++start;
    }
    std::string base;
    for (std::size_t i = start; i < hint.size(); ++i) {
        const char c = hint[i];
        base += (std::isalnum(static_cast<unsigned char>(c)) || c == '_') ? c : '_';
    }
    if (base.empty()) {
        base = "node";
    }
    if (std::isdigit(static_cast<unsigned char>(base.front()))) {
        base.insert(0, 1, '_');
    }
    std::string name = base;
    for (int i = 2; !used.insert(name).second; ++i) {
        name = base + '_' + std::to_string(i);
    }
    return name;
}

bool
mtlxTerminalKind(const std::string& name, MtlxTerminal* kind)
{
    if (name == "surface") {
        *kind = MtlxTerminal::Surface;
    } else if (name == "displacement") {
        *kind = MtlxTerminal::Displacement;
    } else if (name == "volume") {
        *kind = MtlxTerminal::Volume;
    } else {
        return false;
    }
    return true;
}

namespace {
thread_local MtlxFrameScope* activeFrameScope = nullptr;
}

MtlxFrameScope::MtlxFrameScope(double frame)
    : _previous(activeFrameScope)
    , _frame(frame)
{
    activeFrameScope = this;
}

MtlxFrameScope::~MtlxFrameScope()
{
    activeFrameScope = _previous;
}

double
MtlxFrameScope::current()
{
    if (!activeFrameScope) {
        return 1.0;
    }
    activeFrameScope->_timeDependent = true;

    return activeFrameScope->_frame;
}

MtlxExpansion::MtlxExpansion(std::string name, MtlxNode source, MtlxNetwork& network, std::set<std::string>& usedNames,
                             std::map<std::string, MtlxConnection>* shared)
    : _name(std::move(name))
    , _source(std::move(source))
    , _network(network)
    , _usedNames(usedNames)
    , _shared(shared)
{
}

std::string
MtlxExpansion::addNode(const std::string& suffix, MtlxNode node)
{
    std::string name;
    if (suffix.empty() && !_ownNameUsed) {
        // The replaced node's name was reserved when it was emitted, so it is free for exactly one
        // of its replacements; keeping it makes the native network read like the authored one.
        _ownNameUsed = true;
        name = _name;
    } else {
        name = mtlxUniqueName(suffix.empty() ? _name : _name + '_' + suffix, _usedNames);
    }
    _network.nodes[name] = std::move(node);
    return name;
}

const MtlxNode*
MtlxExpansion::nativeNode(const std::string& name) const
{
    const auto it = _network.nodes.find(name);
    return it == _network.nodes.end() ? nullptr : &it->second;
}

const MtlxConnection*
MtlxExpansion::shared(const std::string& key) const
{
    if (!_shared) {
        return nullptr;
    }
    const auto it = _shared->find(key);
    return it == _shared->end() ? nullptr : &it->second;
}

void
MtlxExpansion::share(const std::string& key, const MtlxConnection& connection)
{
    if (_shared) {
        (*_shared)[key] = connection;
    }
}

void
MtlxExpansion::setOutput(const std::string& output, const MtlxConnection& connection)
{
    _outputs[output] = connection;
    _trailing.erase(output);
}

void
MtlxExpansion::setSplitOutput(const std::string& output, const std::vector<MtlxConnection>& ports)
{
    if (ports.empty()) {
        return;
    }
    _outputs[output] = ports.front();
    if (ports.size() > 1) {
        _trailing[output].assign(ports.begin() + 1, ports.end());
    } else {
        _trailing.erase(output);
    }
}

bool
MtlxExpansion::fail(std::string detail)
{
    _error = std::move(detail);
    return false;
}

MtlxBackend::MtlxBackend(std::string context)
    : _context(std::move(context))
{
}

void
MtlxBackend::map(const std::string& nodeDef, MtlxNodeMapping mapping)
{
    _mappings[nodeDef] = std::move(mapping);
}

void
MtlxBackend::reject(const std::string& category)
{
    _rejected.insert(category);
}

void
MtlxBackend::setTerminal(MtlxTerminal terminal, const std::string& name)
{
    _terminals[terminal] = name;
}

void
MtlxBackend::setTerminalConfig(MtlxTerminal terminal, const std::string& key, const PXR_NS::VtValue& value)
{
    _terminalConfig[terminal][key] = value;
}

std::map<std::string, PXR_NS::VtValue>
MtlxBackend::terminalConfig(MtlxTerminal terminal) const
{
    const auto it = _terminalConfig.find(terminal);
    return it == _terminalConfig.end() ? std::map<std::string, PXR_NS::VtValue>() : it->second;
}

void
MtlxBackend::setFallback(MtlxNetwork network)
{
    _fallback = std::move(network);
}

const MtlxNodeMapping*
MtlxBackend::mapping(const std::string& nodeDef) const
{
    const auto it = _mappings.find(nodeDef);
    return it == _mappings.end() ? nullptr : &it->second;
}

bool
MtlxBackend::isAtomic(const std::string& nodeDef) const
{
    const MtlxNodeMapping* found = mapping(nodeDef);
    return found && !found->direct;
}

bool
MtlxBackend::mapsDirectly(const std::string& nodeDef) const
{
    const MtlxNodeMapping* found = mapping(nodeDef);
    return found && found->direct;
}

bool
MtlxBackend::rejectsCategory(const std::string& category) const
{
    return _rejected.count(category) != 0;
}

std::string
MtlxBackend::terminal(MtlxTerminal terminal) const
{
    const auto it = _terminals.find(terminal);
    return it == _terminals.end() ? std::string() : it->second;
}

MtlxNetwork
MtlxBackend::fallback() const
{
    return _fallback;
}

MtlxNetwork
MtlxBackend::fallbackFor(const std::set<MtlxTerminal>& authored) const
{
    MtlxNetwork network = fallback();
    std::set<std::string> wanted { terminal(MtlxTerminal::Surface) };
    for (MtlxTerminal kind : authored) {
        wanted.insert(terminal(kind));
    }
    std::map<std::string, MtlxConnection> kept;
    for (const auto& entry : network.terminals) {
        if (wanted.count(entry.first)) {
            kept.insert(entry);
        }
    }
    if (kept.empty()) {
        return network;
    }
    network.terminals = std::move(kept);
    std::set<std::string> reached;
    std::vector<std::string> pending;
    for (const auto& entry : network.terminals) {
        pending.push_back(entry.second.node);
    }
    while (!pending.empty()) {
        const std::string name = pending.back();
        pending.pop_back();
        const auto node = network.nodes.find(name);
        if ((node == network.nodes.end()) || !reached.insert(name).second) {
            continue;
        }
        for (const auto& connection : node->second.connections) {
            pending.push_back(connection.second.node);
        }
        for (const auto& trailing : node->second.trailing) {
            for (const MtlxConnection& connection : trailing.second) {
                pending.push_back(connection.node);
            }
        }
    }
    for (auto it = network.nodes.begin(); it != network.nodes.end();) {
        it = reached.count(it->first) ? std::next(it) : network.nodes.erase(it);
    }
    return network;
}

NATRON_NAMESPACE_EXIT
