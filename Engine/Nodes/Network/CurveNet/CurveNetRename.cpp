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

#include "CurveNetRename.h"

#include <cstddef>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNamePattern.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kRenamePage = "Controls";

NetworkNodeLayout
renameLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_RENAME;
    layout.label = "Rename";
    layout.description = "Renames curves: the curves a pattern matches take the names another pattern gives, in "
                         "order. Their samples and order are kept.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetRename.png";
    layout.category = "Combine";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kRenamePage };
    layout.searchAliases = { "rename", "name", "relabel", "replace name" };
    layout.buildEffect = &CurveNetRename::BuildEffect;

    const std::string page = kRenamePage;
    layout.attributes = {
        CurveNetGenerator::curveNameAttribute(kCurveNetRenameParamFrom, page, "*",
                                              "The curves to rename: names separated by spaces, where * matches any run "
                                              "of characters and ? any one character. A name without either may count "
                                              "with [1-3] or list letters with [xyz]."),
        CurveNetGenerator::curveNameAttribute(kCurveNetRenameParamTo, page, "",
                                              "The new names, given in turn to the curves Rename From matches, in input "
                                              "order: names separated by spaces, where [1-3] counts and [xyz] lists "
                                              "letters. It must give as many names as Rename From matches curves. Empty "
                                              "renames nothing."),
    };
    CurveNetOperator::addInputAttributes(&layout, page, 1, 1);
    layout.attributes.back().hint = "The curves to rename.";
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

bool
isWildcardToken(const std::string& token)
{
    return token.find_first_of("*?") != std::string::npos;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetRename::BuildEffect(NodePtr node)
{
    return new CurveNetRename(node);
}

CurveNetRename::CurveNetRename(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetRename::~CurveNetRename()
{
}

void
CurveNetRename::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    disableAnimation(kCurveNetRenameParamFrom);
    disableAnimation(kCurveNetRenameParamTo);
}

bool
CurveNetRename::matchFrom(const std::string& pattern,
                          const std::vector<std::string>& names,
                          std::vector<std::string>* matched,
                          std::string* error)
{
    std::string tokens;
    std::istringstream stream(pattern);
    std::string token;

    while (stream >> token) {
        if (isWildcardToken(token) || (token.find_first_of("[]") == std::string::npos)) {
            tokens += token + " ";
            continue;
        }
        std::vector<std::string> expanded;
        if (!expandCurveNames(token, &expanded, error)) {
            return false;
        }
        for (const std::string& name : expanded) {
            tokens += name + " ";
        }
    }
    *matched = matchCurveNames(tokens, names);

    return true;
}

bool
CurveNetRename::cook(const CurveNetCookContext& context,
                     CurveNetSampleSet* out,
                     std::string* error)
{
    std::string from, to;
    if (!readText(kCurveNetRenameParamFrom, &from, error) || !readText(kCurveNetRenameParamTo, &to, error)) {
        return false;
    }
    const CurveNetSampleSetConstPtr input = context.input(0);
    if (!input) {
        return !context.isCancelled();
    }
    std::vector<std::string> names;
    names.reserve(input->curveCount());
    for (std::size_t c = 0; c < input->curveCount(); ++c) {
        names.push_back(input->curve(c).name());
    }

    std::map<std::string, std::string> newNames;
    std::vector<std::string> toNames;
    if (!expandCurveNames(to, &toNames, error)) {
        return false;
    }
    if (!toNames.empty()) {
        std::vector<std::string> matched;
        if (!matchFrom(from, names, &matched, error)) {
            return false;
        }
        if (matched.size() != toNames.size()) {
            *error = "Rename From matches " + std::to_string(matched.size()) + " curves and Rename To gives " + std::to_string(toNames.size()) + " names";

            return false;
        }
        for (std::size_t i = 0; i < matched.size(); ++i) {
            newNames[matched[i]] = toNames[i];
        }
    }

    std::map<std::string, std::string> sourceOfName;
    for (const std::string& name : names) {
        const std::map<std::string, std::string>::const_iterator renamed = newNames.find(name);
        const std::string& result = (renamed == newNames.end()) ? name : renamed->second;
        const std::pair<std::map<std::string, std::string>::iterator, bool> inserted = sourceOfName.insert(std::make_pair(result, name));
        if (!inserted.second) {
            *error = "The curves \"" + inserted.first->second + "\" and \"" + name + "\" would both be named \"" + result + "\"";

            return false;
        }
    }

    for (std::size_t c = 0; c < input->curveCount(); ++c) {
        const CurveNetSampleSet::SampledCurve& curve = input->curve(c);
        CurveNetDescription description;
        if (!CurveNetOperator::describe(context, curve, &description)) {
            return false;
        }
        const std::map<std::string, std::string>::const_iterator renamed = newNames.find(curve.name());
        if (renamed != newNames.end()) {
            description.name = renamed->second;
            CurveNetOperator::applyCurvePage(context.settings(), &description);
        }
        if (!out->addCurve(std::move(description), error)) {
            return false;
        }
    }

    return !context.isCancelled();
} // CurveNetRename::cook

void
registerCurveNetRenamePlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(renameLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
