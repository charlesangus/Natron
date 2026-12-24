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

#ifndef Engine_Kernel_KernelCatalogue_h
#define Engine_Kernel_KernelCatalogue_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <string_view>
#include <vector>

#include <QByteArray>

#include "Global/GlobalDefines.h"

#include "Engine/Kernel/KernelTypes.h"

NATRON_NAMESPACE_ENTER

struct KernelCatalogueParameter {
    std::string name;
    KernelType type;
    // Matches KernelParameter::output: the argument is written by the call.
    bool output = false;
    // Matches KernelParameter::constant: the argument must be a literal.
    bool constant = false;
    // The value used when the argument is left out, in kernel spelling; empty when it is required.
    // Only trailing parameters have one.
    std::string defaultValue;
    std::string description;

    bool optional() const { return !defaultValue.empty(); }
};

struct KernelCatalogueOverload {
    KernelType result;
    std::vector<KernelCatalogueParameter> params;
    // Matches KernelFunctionSignature::variadic.
    bool variadic = false;
    // Narrows the function's contexts for this overload; empty keeps them all. "*" stands for every context.
    std::vector<std::string> contexts;
    std::string description;
};

struct KernelCatalogueFunction {
    std::string name;
    // Context ids the function is available in; "*" stands for every context.
    std::vector<std::string> contexts;
    std::string category;
    std::string summary;
    std::vector<KernelCatalogueOverload> overloads;
    std::string example;
};

struct KernelCatalogueVariable {
    std::string name;
    KernelType type;
    std::string description;
};

struct KernelCatalogueContext {
    std::string id;
    std::string label;
    std::vector<std::string> aliases;
    std::vector<KernelCatalogueVariable> variables;
};

struct KernelCatalogueWord {
    std::string name;
    std::string description;
};

struct KernelCatalogueAttribute {
    std::string name;
    KernelType type;
    std::string description;
};

/**
 * @brief The machine-readable description of the kernel language: builtin functions with their
 * overloads, contexts and their builtin variables, types, keywords and standard attributes.
 *
 * It is read from :/Kernel/KernelCatalogue.json. The singleton is parsed once on first use and
 * is read-only afterwards, so it may be used from any thread.
 **/
class KernelCatalogue {
public:
    /// The catalogue parsed from the bundled resource.
    static const KernelCatalogue& instance();

    /// Parses a catalogue document. Problems are collected in errors() and the offending entry is skipped.
    /// A repeated function name and a context id that names no context are reported too.
    explicit KernelCatalogue(const QByteArray& json);

    /// Empty when the document parsed cleanly.
    const std::vector<std::string>& errors() const { return _errors; }

    const std::vector<KernelCatalogueContext>& contexts() const { return _contexts; }

    /// The context with this id or alias, or nullptr.
    const KernelCatalogueContext* context(std::string_view idOrAlias) const;

    /// The functions with at least one overload valid in a context. An alias resolves to its context,
    /// an unknown id gives an empty list.
    std::vector<const KernelCatalogueFunction*> functionsFor(std::string_view contextId) const;

    /// The overloads of the function with this name that are valid in a context, in catalogue order.
    /// Empty when the name is unknown or has no overload there.
    std::vector<const KernelCatalogueOverload*> overloadsFor(std::string_view name, std::string_view contextId) const;

    /// The function with this name, or nullptr.
    const KernelCatalogueFunction* function(std::string_view name) const;

    const std::vector<KernelCatalogueFunction>& functions() const { return _functions; }

    /// The builtin variables of a context. An alias resolves to its context.
    const std::vector<KernelCatalogueVariable>& variablesFor(std::string_view contextId) const;

    const std::vector<KernelCatalogueWord>& keywords() const { return _keywords; }
    const std::vector<KernelCatalogueWord>& types() const { return _types; }
    const std::vector<KernelCatalogueAttribute>& attributes() const { return _attributes; }

private:
    std::vector<KernelCatalogueContext> _contexts;
    std::vector<KernelCatalogueFunction> _functions;
    std::vector<KernelCatalogueWord> _keywords;
    std::vector<KernelCatalogueWord> _types;
    std::vector<KernelCatalogueAttribute> _attributes;
    std::vector<std::string> _errors;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Kernel_KernelCatalogue_h
