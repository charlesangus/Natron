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

#ifndef NATRON_TESTS_DCTL_DCTLREFERENCE_H
#define NATRON_TESTS_DCTL_DCTLREFERENCE_H

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "DctlShim.h"

namespace dctl {

using TransformFn = float3 (*)(int p_Width, int p_Height, int p_X, int p_Y, float p_R, float p_G, float p_B);

// A DCTL compiled through the shim. Its parameters are the program's namespace globals, so
// setters change state shared by every user of the program; reset() restores the defaults.
class DctlProgram {
public:
    using SupportedFn = std::function<bool()>;

    DctlProgram(std::string name,
                std::vector<ParamBinding> params,
                TransformFn transform,
                std::map<std::string, std::vector<std::string>> declaredCombos,
                SupportedFn supported = SupportedFn());

    const std::string& name() const { return _name; }

    bool hasParam(const std::string& param) const;
    std::vector<std::string> paramNames() const;
    ParamKind paramKind(const std::string& param) const;
    double paramDefault(const std::string& param) const;

    // Throws std::invalid_argument for an unknown name. Combo and checkbox values are rounded
    // to int; a checkbox is on when non-zero.
    void set(const std::string& param, double value) const;
    double get(const std::string& param) const;
    void reset() const;

    // The combo enumerators the wrapper declared, in order; empty for an unknown or non-combo param.
    const std::vector<std::string>& declaredComboEntries(const std::string& param) const;

    // False for parameter states upstream does not define (it reads uninitialised data there);
    // evaluate() throws std::logic_error in such a state.
    bool isSupported() const;

    float3 evaluate(const float3& rgb) const;

    // Evaluates at pixel (x, y) of a width x height frame, for programs that read the position.
    // Throws std::invalid_argument for an empty frame.
    float3 evaluateAt(int width, int height, int x, int y, const float3& rgb) const;

private:
    const ParamBinding& binding(const std::string& param) const;

    std::string _name;
    std::vector<ParamBinding> _params;
    TransformFn _transform;
    std::map<std::string, std::vector<std::string>> _declaredCombos;
    SupportedFn _supported;
};

std::vector<float3> evaluate(const DctlProgram& program, const std::vector<float3>& samples);

// Shared input set for every DCTL parity suite: a grey ramp, log-spaced from -0.1 through 0 to
// 65504; primaries and secondaries over a range of exposures; a few mixed colours; and grey
// codes 0..1 in 1/128 steps for the decode direction.
std::vector<float3> syntheticSamples();

struct DctlComboEntry {
    std::string id;
    std::string label;
};

// Parses the combo DEFINE_UI_PARAMS for `param` out of a DCTL file, ignoring commented-out
// declarations. Throws std::runtime_error when the file or the param is missing.
std::vector<DctlComboEntry> dctlComboEntries(const std::string& path, const std::string& param);

struct DctlParamDecl {
    std::string name;
    std::string label;
    ParamKind kind;
    double defaultValue;
    // Sliders only.
    double minValue = 0.0;
    double maxValue = 0.0;
    double step = 0.0;
    // Combos only.
    std::vector<DctlComboEntry> comboEntries;
};

// Parses the DEFINE_UI_PARAMS declarations that sit commented out behind "//", in file order:
// the optional parameter sets a DCTL enables by uncommenting them. Throws std::runtime_error when
// the file is missing or a declaration is malformed.
std::vector<DctlParamDecl> dctlCommentedParams(const std::string& path);

// Splits a DCTL_COMBO_ENUMERATORS spelling ("a, b, c") into identifiers.
std::vector<std::string> splitEnumeratorSpelling(const char* spelling);

// Absolute paths of a vendored upstream file (relative to the open-display-transform root) and
// of a file under Tests/Dctl/fixtures.
std::string dctlUpstreamPath(const std::string& relativePath);
std::string dctlFixturePath(const std::string& relativePath);

} // namespace dctl

#endif // NATRON_TESTS_DCTL_DCTLREFERENCE_H
