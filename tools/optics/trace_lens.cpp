/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

/*
 * Loads a .zmx through Natron's optics engine and prints its first-order facts as JSON: per-meridian
 * paraxial focal length, back focal distance, entrance pupil and f-number, the squeeze, the total
 * track, and the image-plane shift from infinity to a close focus distance in each meridian. With
 * --rays it also traces the given rays sequentially to the lens's image plane. tools/optics/reconstruct
 * checks its numpy tracer against this output. Build it from the repository root (no Natron or Qt
 * dependency):
 *
 *   g++ -std=c++20 -O1 -I. tools/optics/trace_lens.cpp Engine/Optics/ZemaxParser.cpp \
 *       Engine/Optics/DatParser.cpp Engine/Optics/Prescription.cpp Engine/Optics/BuiltinLenses.cpp \
 *       Engine/Optics/Paraxial.cpp Engine/Optics/Glass.cpp Engine/Optics/Trace.cpp \
 *       Engine/Optics/Coating.cpp Engine/Optics/PupilTerms.cpp -o <output>
 *
 * usage: trace_lens [--glass <glass.json>] [--vendor <name>] [--focus <mm>] [--rays <file>] <lens.zmx>
 *
 * --glass defaults to Gui/Resources/Optics/glass.json under the current directory, --vendor to
 * Schott (the glassVendor knob's default) and --focus to 5000. A rays file has one ray per line,
 * "<wavelength nm> <x> <y> <z> <dx> <dy> <dz>"; each prints as [valid, x, y, z, dx, dy, dz] on the
 * image plane.
 */

#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "Engine/Optics/Glass.h"
#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/Trace.h"
#include "Engine/Optics/ZemaxParser.h"

using namespace Natron::Optics;

namespace {

std::string
num(double v)
{
    if (!std::isfinite(v)) {
        return "null";
    }
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%.17g", v);

    return buffer;
}

std::string
quoted(const std::string& s)
{
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if ((unsigned char)c < 0x20) {
            char buffer[8];
            std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
            out += buffer;
        } else {
            out += c;
        }
    }

    return out + "\"";
}

std::string
meridianJson(const Prescription& lens,
             Meridian meridian,
             double focusMm)
{
    ParaxialFacts f;
    std::string error;
    if (!paraxialFacts(lens, &f, &error, {}, meridian)) {
        return "{\"error\": " + quoted(error) + "}";
    }
    std::string out = "{\"efl\": " + num(f.effectiveFocalLength) + ", \"bfd\": " + num(f.backFocalDistance) + ", \"backFocusZ\": " + num(f.backFocusZ) + ", \"frontFocusZ\": " + num(f.frontFocusZ) + ", \"entrancePupilZ\": " + num(f.entrancePupilZ) + ", \"entrancePupilSemiDiameter\": " + num(f.entrancePupilSemiDiameter) + ", \"fNumber\": " + num(f.paraxialFNumber);
    double z = 0.;
    if (focusTo(lens, focusMm, &z, &error, {}, meridian)) {
        out += ", \"focusZ\": " + num(z) + ", \"focusShift\": " + num(z - f.backFocusZ);
    } else {
        out += ", \"focusError\": " + quoted(error);
    }

    return out + "}";
}

bool
readRays(const std::string& path,
         std::vector<double>* wavelengths,
         std::vector<std::pair<int, Ray>>* rays)
{
    std::ifstream in(path);
    if (!in) {
        return false;
    }
    std::map<double, int> index;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream fields(line);
        double w;
        Ray r;
        if (!(fields >> w >> r.position.x >> r.position.y >> r.position.z >> r.direction.x >> r.direction.y >> r.direction.z)) {
            continue;
        }
        const auto it = index.emplace(w, (int)wavelengths->size());
        if (it.second) {
            wavelengths->push_back(w);
        }
        rays->emplace_back(it.first->second, r);
    }

    return true;
}

} // namespace

int
main(int argc,
     char** argv)
{
    std::string glassPath = "Gui/Resources/Optics/glass.json", vendor = "Schott", raysPath, lensPath;
    double focusMm = 5000.;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if ((a == "--glass" || a == "--vendor" || a == "--focus" || a == "--rays") && i + 1 < argc) {
            const std::string v = argv[++i];
            if (a == "--glass") {
                glassPath = v;
            } else if (a == "--vendor") {
                vendor = v;
            } else if (a == "--focus") {
                focusMm = std::stod(v);
            } else {
                raysPath = v;
            }
        } else if (lensPath.empty() && a.rfind("--", 0) != 0) {
            lensPath = a;
        } else {
            std::fprintf(stderr, "usage: trace_lens [--glass <glass.json>] [--vendor <name>] [--focus <mm>] [--rays <file>] <lens.zmx>\n");

            return 2;
        }
    }
    if (lensPath.empty()) {
        std::fprintf(stderr, "trace_lens: no lens file given\n");

        return 2;
    }
    GlassCatalogue::setSharedPath(glassPath);
    std::string glassError;
    const GlassCatalogue& catalogue = GlassCatalogue::shared(&glassError);
    if (!glassError.empty()) {
        std::fprintf(stderr, "trace_lens: %s\n", glassError.c_str());

        return 1;
    }
    Prescription lens;
    LensFileError error;
    if (!loadLensFile(lensPath, &lens, &error)) {
        std::fprintf(stderr, "trace_lens: %s: %s\n", lensPath.c_str(), error.text().c_str());

        return 1;
    }

    std::string out = "{\"name\": " + quoted(lens.name) + ", \"surfaces\": " + std::to_string(lens.surfaces.size()) + ", \"stop\": " + std::to_string(lens.stopIndex()) + ", \"totalTrack\": " + num(lens.totalTrack()) + ", \"imageDistance\": " + (lens.imageDistance ? num(*lens.imageDistance) : "null") + ", \"fileFNumber\": " + num(lens.fNumber) + ", \"frontSemiDiameter\": " + num(lens.surfaces.front().semiDiameter) + ", \"focusDistance\": " + num(focusMm);
    out += ", \"y\": " + meridianJson(lens, Meridian::YZ, focusMm);
    out += ", \"x\": " + meridianJson(lens, Meridian::XZ, focusMm);
    double sq = 0.;
    std::string sqError;
    out += ", \"squeeze\": " + (squeeze(lens, &sq, &sqError) ? num(sq) : "null");

    if (!raysPath.empty()) {
        std::vector<double> wavelengths;
        std::vector<std::pair<int, Ray>> rays;
        if (!readRays(raysPath, &wavelengths, &rays)) {
            std::fprintf(stderr, "trace_lens: cannot read %s\n", raysPath.c_str());

            return 1;
        }
        const TraceSystem system(lens, catalogue, vendor, 0., wavelengths);
        out += ", \"imagePlaneZ\": " + num(system.imagePlaneZ()) + ", \"rays\": [";
        for (size_t i = 0; i < rays.size(); ++i) {
            const TraceResult r = system.traceSequential(rays[i].second, rays[i].first);
            const Ray& o = r.ray;
            out += (i ? ", [" : "[") + std::string(r.valid ? "true" : "false") + ", " + num(o.position.x) + ", " + num(o.position.y) + ", " + num(o.position.z) + ", " + num(o.direction.x) + ", " + num(o.direction.y) + ", " + num(o.direction.z) + "]";
        }
        out += "]";
    }
    std::printf("%s}\n", out.c_str());

    return 0;
}
