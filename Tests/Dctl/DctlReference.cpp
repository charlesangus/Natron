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

#include "DctlReference.h"

#include <cmath>
#include <cstddef>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace dctl {

DctlProgram::DctlProgram(std::string name,
                         std::vector<ParamBinding> params,
                         TransformFn transform,
                         std::map<std::string, std::vector<std::string>> declaredCombos,
                         SupportedFn supported)
    : _name(std::move(name))
    , _params(std::move(params))
    , _transform(transform)
    , _declaredCombos(std::move(declaredCombos))
    , _supported(std::move(supported))
{
}

const ParamBinding&
DctlProgram::binding(const std::string& param) const
{
    for (const ParamBinding& b : _params) {
        if (param == b.name) {
            return b;
        }
    }
    throw std::invalid_argument("DCTL program " + _name + " has no parameter " + param);
}

bool
DctlProgram::hasParam(const std::string& param) const
{
    for (const ParamBinding& b : _params) {
        if (param == b.name) {
            return true;
        }
    }
    return false;
}

std::vector<std::string>
DctlProgram::paramNames() const
{
    std::vector<std::string> names;
    names.reserve(_params.size());
    for (const ParamBinding& b : _params) {
        names.emplace_back(b.name);
    }
    return names;
}

ParamKind
DctlProgram::paramKind(const std::string& param) const
{
    return binding(param).kind;
}

double
DctlProgram::paramDefault(const std::string& param) const
{
    return binding(param).defaultValue;
}

namespace {

    void
    store(const ParamBinding& b, double value)
    {
        switch (b.kind) {
        case ParamKind::SliderFloat:
            *static_cast<float*>(b.storage) = static_cast<float>(value);
            break;
        case ParamKind::CheckBox:
            *static_cast<bool*>(b.storage) = std::lround(value) != 0;
            break;
        case ParamKind::Combo:
            *static_cast<int*>(b.storage) = static_cast<int>(std::lround(value));
            break;
        }
    }

} // namespace

void
DctlProgram::set(const std::string& param, double value) const
{
    store(binding(param), value);
}

double
DctlProgram::get(const std::string& param) const
{
    const ParamBinding& b = binding(param);
    switch (b.kind) {
    case ParamKind::SliderFloat:
        return *static_cast<const float*>(b.storage);
    case ParamKind::CheckBox:
        return *static_cast<const bool*>(b.storage) ? 1.0 : 0.0;
    case ParamKind::Combo:
        return *static_cast<const int*>(b.storage);
    }
    return 0.0;
}

void
DctlProgram::reset() const
{
    for (const ParamBinding& b : _params) {
        store(b, b.defaultValue);
    }
}

const std::vector<std::string>&
DctlProgram::declaredComboEntries(const std::string& param) const
{
    static const std::vector<std::string> none;
    auto it = _declaredCombos.find(param);
    return it == _declaredCombos.end() ? none : it->second;
}

bool
DctlProgram::isSupported() const
{
    return !_supported || _supported();
}

float3
DctlProgram::evaluate(const float3& rgb) const
{
    if (!isSupported()) {
        throw std::logic_error("DCTL program " + _name + " evaluated in an unsupported parameter state");
    }
    return _transform(1, 1, 0, 0, rgb.x, rgb.y, rgb.z);
}

float3
DctlProgram::evaluateAt(int width, int height, int x, int y, const float3& rgb) const
{
    if (width <= 0 || height <= 0) {
        throw std::invalid_argument("DCTL program " + _name + " evaluated on an empty frame");
    }
    if (!isSupported()) {
        throw std::logic_error("DCTL program " + _name + " evaluated in an unsupported parameter state");
    }
    return _transform(width, height, x, y, rgb.x, rgb.y, rgb.z);
}

std::vector<float3>
evaluate(const DctlProgram& program, const std::vector<float3>& samples)
{
    std::vector<float3> out;
    out.reserve(samples.size());
    for (const float3& s : samples) {
        out.push_back(program.evaluate(s));
    }
    return out;
}

std::vector<float3>
syntheticSamples()
{
    std::vector<float3> samples;
    const auto grey = [&samples](float v) { samples.push_back(make_float3(v, v, v)); };

    // Negative greys, -0.1 down to -1e-6 in log steps of a third of a decade.
    for (int i = 0; i <= 15; ++i) {
        grey(static_cast<float>(-0.1 * std::pow(10.0, -i / 3.0)));
    }
    grey(0.0f);
    // Positive greys, 1e-6 up to 65504 at eight steps per decade.
    const double logLo = -6.0;
    const double logHi = std::log10(65504.0);
    const int positiveSteps = static_cast<int>(std::ceil((logHi - logLo) * 8.0));
    for (int i = 0; i <= positiveSteps; ++i) {
        grey(static_cast<float>(std::pow(10.0, logLo + (logHi - logLo) * i / positiveSteps)));
    }
    grey(65504.0f);
    grey(0.18f);
    grey(1.0f);

    const float3 hues[] = {
        make_float3(1.0f, 0.0f, 0.0f),
        make_float3(0.0f, 1.0f, 0.0f),
        make_float3(0.0f, 0.0f, 1.0f),
        make_float3(0.0f, 1.0f, 1.0f),
        make_float3(1.0f, 0.0f, 1.0f),
        make_float3(1.0f, 1.0f, 0.0f),
    };
    for (int stops = -8; stops <= 8; stops += 2) {
        const float exposure = std::ldexp(1.0f, stops);
        for (const float3& h : hues) {
            samples.push_back(h * exposure);
        }
    }

    const float3 mixed[] = {
        make_float3(0.18f, 0.5f, 0.02f),
        make_float3(0.9f, 0.2f, 0.05f),
        make_float3(0.03f, 0.08f, 0.6f),
        make_float3(-0.02f, 0.3f, 1.5f),
        make_float3(4.0f, 2.5f, 0.75f),
        make_float3(0.5f, -0.05f, 0.25f),
        make_float3(120.0f, 40.0f, 8.0f),
        make_float3(1e-4f, 3e-3f, 2e-2f),
    };
    for (const float3& m : mixed) {
        samples.push_back(m);
    }

    for (int i = 0; i <= 128; ++i) {
        grey(static_cast<float>(i) / 128.0f);
    }
    return samples;
}

namespace {

    std::string
    readFile(const std::string& path)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            throw std::runtime_error("cannot read " + path);
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    // Blanks out comments, keeping string literals intact: upstream tooltips hold URLs whose "//"
    // would otherwise read as a comment start.
    std::string
    stripComments(const std::string& src)
    {
        std::string out;
        out.reserve(src.size());
        std::size_t i = 0;
        const std::size_t n = src.size();
        while (i < n) {
            const char c = src[i];
            if (c == '"' || c == '\'') {
                const char quote = c;
                out += src[i++];
                while (i < n && src[i] != quote && src[i] != '\n') {
                    if (src[i] == '\\' && i + 1 < n) {
                        out += src[i++];
                    }
                    out += src[i++];
                }
                if (i < n) {
                    out += src[i++];
                }
            } else if (c == '/' && i + 1 < n && src[i + 1] == '/') {
                while (i < n && src[i] != '\n') {
                    ++i;
                }
            } else if (c == '/' && i + 1 < n && src[i + 1] == '*') {
                i += 2;
                while (i + 1 < n && !(src[i] == '*' && src[i + 1] == '/')) {
                    ++i;
                }
                i = i + 1 < n ? i + 2 : n;
                out += ' ';
            } else {
                out += src[i++];
            }
        }
        return out;
    }

    std::string
    trim(const std::string& s)
    {
        const char* ws = " \t\r\n";
        const std::size_t b = s.find_first_not_of(ws);
        if (b == std::string::npos) {
            return std::string();
        }
        const std::size_t e = s.find_last_not_of(ws);
        return s.substr(b, e - b + 1);
    }

    // Splits at commas outside parentheses and braces.
    std::vector<std::string>
    splitTopLevel(const std::string& s)
    {
        std::vector<std::string> parts;
        int depth = 0;
        std::string cur;
        for (char c : s) {
            if (c == '(' || c == '{') {
                ++depth;
            } else if (c == ')' || c == '}') {
                --depth;
            }
            if (c == ',' && depth == 0) {
                parts.push_back(trim(cur));
                cur.clear();
            } else {
                cur += c;
            }
        }
        parts.push_back(trim(cur));
        return parts;
    }

    std::vector<std::string>
    braceList(const std::string& arg)
    {
        if (arg.size() < 2 || arg.front() != '{' || arg.back() != '}') {
            throw std::runtime_error("expected a brace list, got: " + arg);
        }
        return splitTopLevel(arg.substr(1, arg.size() - 2));
    }

    bool
    isIdentChar(char c)
    {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    }

} // namespace

std::vector<DctlComboEntry>
dctlComboEntries(const std::string& path, const std::string& param)
{
    const std::string src = stripComments(readFile(path));
    static const std::string kMacro = "DEFINE_UI_PARAMS";
    std::size_t pos = 0;
    while ((pos = src.find(kMacro, pos)) != std::string::npos) {
        const bool boundary = pos == 0 || !isIdentChar(src[pos - 1]);
        std::size_t open = pos + kMacro.size();
        pos = open;
        if (!boundary || (open < src.size() && isIdentChar(src[open]))) {
            continue;
        }
        while (open < src.size() && (src[open] == ' ' || src[open] == '\t')) {
            ++open;
        }
        if (open >= src.size() || src[open] != '(') {
            continue;
        }
        int depth = 0;
        std::size_t close = open;
        for (; close < src.size(); ++close) {
            if (src[close] == '(') {
                ++depth;
            } else if (src[close] == ')' && --depth == 0) {
                break;
            }
        }
        if (close >= src.size()) {
            throw std::runtime_error("unterminated DEFINE_UI_PARAMS in " + path);
        }
        const std::vector<std::string> args = splitTopLevel(src.substr(open + 1, close - open - 1));
        pos = close;
        if (args.size() < 6 || args[0] != param || args[2] != "DCTLUI_COMBO_BOX") {
            continue;
        }
        const std::vector<std::string> ids = braceList(args[4]);
        const std::vector<std::string> labels = braceList(args[5]);
        if (ids.size() != labels.size()) {
            throw std::runtime_error("combo " + param + " in " + path + " has " + std::to_string(ids.size()) + " enumerators but " + std::to_string(labels.size()) + " labels");
        }
        std::vector<DctlComboEntry> entries;
        for (std::size_t i = 0; i < ids.size(); ++i) {
            entries.push_back(DctlComboEntry { ids[i], labels[i] });
        }
        return entries;
    }
    throw std::runtime_error("no combo DEFINE_UI_PARAMS for " + param + " in " + path);
}

namespace {

    ParamKind
    declKind(const std::string& kind, const std::string& where)
    {
        if (kind == "DCTLUI_SLIDER_FLOAT") {
            return ParamKind::SliderFloat;
        }
        if (kind == "DCTLUI_CHECK_BOX") {
            return ParamKind::CheckBox;
        }
        if (kind == "DCTLUI_COMBO_BOX") {
            return ParamKind::Combo;
        }
        throw std::runtime_error("unknown DEFINE_UI_PARAMS kind " + kind + " in " + where);
    }

    double
    declNumber(const std::string& text, const std::string& where)
    {
        std::size_t used = 0;
        double value = 0.0;
        try {
            value = std::stod(text, &used);
        } catch (const std::exception&) {
            used = 0;
        }
        if (used == 0 || used != text.size()) {
            throw std::runtime_error("expected a number, got '" + text + "' in " + where);
        }
        return value;
    }

} // namespace

std::vector<DctlParamDecl>
dctlCommentedParams(const std::string& path)
{
    std::istringstream lines(readFile(path));
    static const std::string kMacro = "DEFINE_UI_PARAMS";
    std::vector<DctlParamDecl> decls;
    std::string line;
    int lineNumber = 0;
    while (std::getline(lines, line)) {
        ++lineNumber;
        const std::string body = trim(line);
        if (body.compare(0, 2, "//") != 0) {
            continue;
        }
        const std::string code = trim(body.substr(body.find_first_not_of('/')));
        if (code.compare(0, kMacro.size(), kMacro) != 0) {
            continue;
        }
        const std::string where = path + ":" + std::to_string(lineNumber);
        const std::size_t open = code.find('(', kMacro.size());
        const std::size_t close = code.rfind(')');
        if (open == std::string::npos || close == std::string::npos || close < open || trim(code.substr(kMacro.size(), open - kMacro.size())) != "") {
            throw std::runtime_error("malformed commented DEFINE_UI_PARAMS at " + where);
        }
        const std::vector<std::string> args = splitTopLevel(code.substr(open + 1, close - open - 1));
        if (args.size() < 4) {
            throw std::runtime_error("commented DEFINE_UI_PARAMS with too few arguments at " + where);
        }
        DctlParamDecl decl;
        decl.name = args[0];
        decl.label = args[1];
        decl.kind = declKind(args[2], where);
        decl.defaultValue = declNumber(args[3], where);
        if (decl.kind == ParamKind::SliderFloat) {
            if (args.size() != 7) {
                throw std::runtime_error("slider DEFINE_UI_PARAMS needs default, min, max and step at " + where);
            }
            decl.minValue = declNumber(args[4], where);
            decl.maxValue = declNumber(args[5], where);
            decl.step = declNumber(args[6], where);
        } else if (decl.kind == ParamKind::Combo) {
            if (args.size() != 6) {
                throw std::runtime_error("combo DEFINE_UI_PARAMS needs enumerators and labels at " + where);
            }
            const std::vector<std::string> ids = braceList(args[4]);
            const std::vector<std::string> labels = braceList(args[5]);
            if (ids.size() != labels.size()) {
                throw std::runtime_error("combo " + decl.name + " has mismatched enumerators and labels at " + where);
            }
            for (std::size_t i = 0; i < ids.size(); ++i) {
                decl.comboEntries.push_back(DctlComboEntry { ids[i], labels[i] });
            }
        } else if (args.size() != 4) {
            throw std::runtime_error("checkbox DEFINE_UI_PARAMS takes only a default at " + where);
        }
        decls.push_back(std::move(decl));
    }
    return decls;
}

std::vector<std::string>
splitEnumeratorSpelling(const char* spelling)
{
    std::vector<std::string> ids = splitTopLevel(spelling ? spelling : "");
    if (ids.size() == 1 && ids.front().empty()) {
        ids.clear();
    }
    return ids;
}

std::string
dctlUpstreamPath(const std::string& relativePath)
{
    return std::string(NATRON_TESTS_SOURCE_DIR) + "/Tests/Dctl/upstream/open-display-transform/" + relativePath;
}

std::string
dctlFixturePath(const std::string& relativePath)
{
    return std::string(NATRON_TESTS_SOURCE_DIR) + "/Tests/Dctl/fixtures/" + relativePath;
}

} // namespace dctl
