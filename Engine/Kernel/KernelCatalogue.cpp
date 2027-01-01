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

#include "KernelCatalogue.h"

#include <algorithm>
#include <optional>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

NATRON_NAMESPACE_ENTER

namespace {

constexpr KernelBaseType kBaseTypes[] = {
    KernelBaseType::eVoid,
    KernelBaseType::eInt,
    KernelBaseType::eFloat,
    KernelBaseType::eVector2,
    KernelBaseType::eVector,
    KernelBaseType::eVector4,
    KernelBaseType::eMatrix3,
    KernelBaseType::eMatrix,
    KernelBaseType::eString,
    KernelBaseType::eDict,
};

std::optional<KernelType>
parseType(std::string spelling)
{
    bool array = false;
    if (spelling.size() > 2 && spelling.compare(spelling.size() - 2, 2, "[]") == 0) {
        array = true;
        spelling.resize(spelling.size() - 2);
    }
    for (KernelBaseType base : kBaseTypes) {
        if (spelling == kernelBaseTypeName(base)) {
            return KernelType(base, array);
        }
    }
    return std::nullopt;
}

std::string
str(const QJsonObject& o, const char* key)
{
    return o.value(QLatin1String(key)).toString().toStdString();
}

std::vector<std::string>
strings(const QJsonObject& o, const char* key)
{
    std::vector<std::string> out;
    const QJsonArray a = o.value(QLatin1String(key)).toArray();
    for (const QJsonValue& v : a) {
        out.push_back(v.toString().toStdString());
    }
    return out;
}

class Reader {
public:
    explicit Reader(std::vector<std::string>& errors)
        : _errors(errors)
    {
    }

    void error(const std::string& where, const std::string& what) { _errors.push_back(where + ": " + what); }

    bool type(const QJsonObject& o, const char* key, const std::string& where, KernelType* out)
    {
        const std::string spelling = str(o, key);
        const std::optional<KernelType> t = parseType(spelling);
        if (!t) {
            error(where, std::string("unknown type '") + spelling + "' in '" + key + "'");
            return false;
        }
        *out = *t;
        return true;
    }

    bool overload(const QJsonObject& o, const std::string& where, KernelCatalogueOverload* out)
    {
        if (!type(o, "result", where, &out->result)) {
            return false;
        }
        out->variadic = o.value(QLatin1String("variadic")).toBool(false);
        out->description = str(o, "description");
        out->contexts = strings(o, "contexts");
        for (const QJsonValue& pv : o.value(QLatin1String("params")).toArray()) {
            const QJsonObject po = pv.toObject();
            KernelCatalogueParameter p;
            p.name = str(po, "name");
            const std::string at = where + " parameter '" + p.name + "'";
            if (!type(po, "type", at, &p.type)) {
                return false;
            }
            p.output = po.value(QLatin1String("output")).toBool(false);
            p.constant = po.value(QLatin1String("constant")).toBool(false);
            p.defaultValue = str(po, "default");
            p.description = str(po, "description");
            if (!p.optional() && !out->params.empty() && out->params.back().optional()) {
                error(at, "a required parameter follows an optional one");
                return false;
            }
            out->params.push_back(std::move(p));
        }
        return true;
    }

private:
    std::vector<std::string>& _errors;
};

bool
mentions(const KernelCatalogueContext& c, std::string_view id)
{
    return c.id == id || std::find(c.aliases.begin(), c.aliases.end(), id) != c.aliases.end();
}

bool
listsContext(const std::vector<std::string>& contexts, const KernelCatalogueContext& c)
{
    return std::find(contexts.begin(), contexts.end(), "*") != contexts.end()
        || std::find(contexts.begin(), contexts.end(), c.id) != contexts.end();
}

bool
validIn(const KernelCatalogueFunction& f, const KernelCatalogueOverload& o, const KernelCatalogueContext& c)
{
    return listsContext(f.contexts, c) && (o.contexts.empty() || listsContext(o.contexts, c));
}

} // namespace

KernelCatalogue::KernelCatalogue(const QByteArray& json)
{
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parseError);
    if (doc.isNull() || !doc.isObject()) {
        _errors.push_back("catalogue is not a JSON object: " + parseError.errorString().toStdString());
        return;
    }
    const QJsonObject root = doc.object();
    Reader reader(_errors);

    for (const QJsonValue& cv : root.value(QLatin1String("contexts")).toArray()) {
        const QJsonObject co = cv.toObject();
        KernelCatalogueContext c;
        c.id = str(co, "id");
        c.label = str(co, "label");
        c.aliases = strings(co, "aliases");
        for (const QJsonValue& vv : co.value(QLatin1String("variables")).toArray()) {
            const QJsonObject vo = vv.toObject();
            KernelCatalogueVariable v;
            v.name = str(vo, "name");
            v.description = str(vo, "description");
            if (!reader.type(vo, "type", "context '" + c.id + "' variable '" + v.name + "'", &v.type)) {
                continue;
            }
            c.variables.push_back(std::move(v));
        }
        _contexts.push_back(std::move(c));
    }

    for (const QJsonValue& fv : root.value(QLatin1String("functions")).toArray()) {
        const QJsonObject fo = fv.toObject();
        KernelCatalogueFunction f;
        f.name = str(fo, "name");
        f.contexts = strings(fo, "contexts");
        f.category = str(fo, "category");
        f.summary = str(fo, "summary");
        f.example = str(fo, "example");
        bool ok = !f.name.empty();
        if (!ok) {
            reader.error("functions", "entry without a name");
            continue;
        }
        for (const QJsonValue& ov : fo.value(QLatin1String("overloads")).toArray()) {
            KernelCatalogueOverload o;
            if (!reader.overload(ov.toObject(), "function '" + f.name + "'", &o)) {
                ok = false;
                break;
            }
            f.overloads.push_back(std::move(o));
        }
        if (ok) {
            _functions.push_back(std::move(f));
        }
    }

    for (const QJsonValue& kv : root.value(QLatin1String("keywords")).toArray()) {
        const QJsonObject ko = kv.toObject();
        _keywords.push_back({ str(ko, "name"), str(ko, "description") });
    }
    for (const QJsonValue& tv : root.value(QLatin1String("types")).toArray()) {
        const QJsonObject to = tv.toObject();
        _types.push_back({ str(to, "name"), str(to, "description") });
    }
    for (const QJsonValue& av : root.value(QLatin1String("attributes")).toArray()) {
        const QJsonObject ao = av.toObject();
        KernelCatalogueAttribute a;
        a.name = str(ao, "name");
        a.description = str(ao, "description");
        if (reader.type(ao, "type", "attribute '" + a.name + "'", &a.type)) {
            _attributes.push_back(std::move(a));
        }
    }

    // function() returns the first entry of a name and an unknown context id matches nothing, so
    // either mistake would make an entry vanish without a trace.
    const auto checkContexts = [&](const std::vector<std::string>& ids, const std::string& where) {
        for (const std::string& id : ids) {
            if (id != "*" && context(id) == nullptr) {
                reader.error(where, "unknown context '" + id + "'");
            }
        }
    };
    for (std::size_t i = 0; i < _functions.size(); ++i) {
        const KernelCatalogueFunction& f = _functions[i];
        const std::string where = "function '" + f.name + "'";
        for (std::size_t j = 0; j < i; ++j) {
            if (_functions[j].name == f.name) {
                reader.error(where, "catalogued more than once");
                break;
            }
        }
        checkContexts(f.contexts, where);
        for (const KernelCatalogueOverload& o : f.overloads) {
            checkContexts(o.contexts, where);
        }
    }
}

const KernelCatalogue&
KernelCatalogue::instance()
{
    static const KernelCatalogue catalogue = [] {
        QFile file(QString::fromUtf8(":/Kernel/KernelCatalogue.json"));
        if (!file.open(QIODevice::ReadOnly)) {
            KernelCatalogue missing { QByteArray() };
            missing._errors.push_back("resource :/Kernel/KernelCatalogue.json cannot be opened");
            return missing;
        }
        return KernelCatalogue(file.readAll());
    }();
    return catalogue;
}

const KernelCatalogueContext*
KernelCatalogue::context(std::string_view idOrAlias) const
{
    for (const KernelCatalogueContext& c : _contexts) {
        if (mentions(c, idOrAlias)) {
            return &c;
        }
    }
    return nullptr;
}

std::vector<const KernelCatalogueFunction*>
KernelCatalogue::functionsFor(std::string_view contextId) const
{
    std::vector<const KernelCatalogueFunction*> out;
    const KernelCatalogueContext* c = context(contextId);
    if (c == nullptr) {
        return out;
    }
    for (const KernelCatalogueFunction& f : _functions) {
        if (std::any_of(f.overloads.begin(), f.overloads.end(),
                        [&](const KernelCatalogueOverload& o) { return validIn(f, o, *c); })) {
            out.push_back(&f);
        }
    }
    return out;
}

std::vector<const KernelCatalogueOverload*>
KernelCatalogue::overloadsFor(std::string_view name, std::string_view contextId) const
{
    std::vector<const KernelCatalogueOverload*> out;
    const KernelCatalogueContext* c = context(contextId);
    const KernelCatalogueFunction* f = function(name);
    if (c == nullptr || f == nullptr) {
        return out;
    }
    for (const KernelCatalogueOverload& o : f->overloads) {
        if (validIn(*f, o, *c)) {
            out.push_back(&o);
        }
    }
    return out;
}

const KernelCatalogueFunction*
KernelCatalogue::function(std::string_view name) const
{
    for (const KernelCatalogueFunction& f : _functions) {
        if (f.name == name) {
            return &f;
        }
    }
    return nullptr;
}

const std::vector<KernelCatalogueVariable>&
KernelCatalogue::variablesFor(std::string_view contextId) const
{
    static const std::vector<KernelCatalogueVariable> none;
    const KernelCatalogueContext* c = context(contextId);
    return c != nullptr ? c->variables : none;
}

NATRON_NAMESPACE_EXIT
