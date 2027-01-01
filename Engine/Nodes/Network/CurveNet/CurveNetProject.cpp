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

#include "CurveNetProject.h"

#include <cmath>
#include <cstddef>
#include <map>
#include <mutex>
#include <set>
#include <utility>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/ContentHasher.h"
#include "Engine/Format.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNamePattern.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Scene/GeoCameraProjection.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kProjectPage = "Project";

NetworkNodeLayout
projectLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_PROJECT;
    layout.label = "Project";
    layout.description = "Projects 3D points through a scene camera onto the project format: each triple of curves "
                         "<name>_x, <name>_y and <name>_z becomes <name>_x and <name>_y in canonical coordinates, "
                         "and <name>_depth, the distance in front of the camera, replacing any <name>_depth already there. "
                         "The other curves pass through.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetProject.png";
    layout.category = "Combine";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kProjectPage };
    layout.searchAliases = { "project", "camera", "screen space", "3d to 2d", "world to screen" };
    layout.buildEffect = &CurveNetProject::BuildEffect;

    const std::string page = kProjectPage;
    layout.attributes = {
        CurveNetSourceReader::sourceAttribute(page),
        CurveNetSourceReader::cameraAttribute(page),
        CurveNetGenerator::choiceAttribute(kCurveNetProjectParamFitMode, page, { "fill", "horizontal", "vertical", "expand" },
                                           (int)CurveNetProjectFitMode::Expand,
                                           "How the camera's aperture is fitted to the project format when their shapes "
                                           "differ. Fill crops the aperture to the format; Horizontal keeps its width; "
                                           "Vertical keeps its height; Expand grows it until all of it is seen, as the "
                                           "viewer shows the scene through a camera."),
        CurveNetOperator::scopeAttribute(page),
    };
    CurveNetOperator::addInputAttributes(&layout, page, 1, 1);
    layout.attributes.back().hint = "The 3D points to project, as triples of curves named <name>_x, <name>_y and <name>_z.";
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

Format
projectFormat(const AppInstancePtr& app)
{
    Format format(0, 0, 1920, 1080, "", 1.);
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (project) {
        project->getProjectDefaultFormat(&format);
    }

    return format;
}

bool
endsWith(const std::string& text,
         const std::string& suffix)
{
    return (text.size() > suffix.size()) && (text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0);
}

struct Triple {
    std::string prefix;
    const CurveNetSampleSet::SampledCurve* x = nullptr;
    const CurveNetSampleSet::SampledCurve* y = nullptr;
    const CurveNetSampleSet::SampledCurve* z = nullptr;
};

// What the camera is at one frame: the matrix to the frame, and its position and viewing axis
// in world space.
struct CameraAt {
    std::array<double, 16> worldToFrame;
    std::array<double, 3> position;
    std::array<double, 3> forward;
};

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetProject::BuildEffect(NodePtr node)
{
    return new CurveNetProject(node);
}

CurveNetProject::CurveNetProject(NodePtr node)
    : CurveNetSourceReader(node, SourceKind::Scene)
{
}

CurveNetProject::~CurveNetProject()
{
}

void
CurveNetProject::initializeKnobs()
{
    CurveNetSourceReader::initializeKnobs();
    disableAnimation(kCurveNetProjectParamFitMode);
    disableAnimation(kCurveNetOperatorParamScope);
}

void
CurveNetProject::appendNodeContentHash(ContentHasher& h) const
{
    CurveNetSourceReader::appendNodeContentHash(h);
    const Format format = projectFormat(getApp());
    h.appendI64(format.x1);
    h.appendI64(format.y1);
    h.appendI64(format.x2);
    h.appendI64(format.y2);
    h.appendDouble(format.getPixelAspectRatio());
}

bool
CurveNetProject::projectPoint(const std::array<double, 16>& worldToFrame,
                              const Format& format,
                              const std::array<double, 3>& world,
                              std::array<double, 2>* canonical)
{
    double h[4];
    for (int c = 0; c < 4; ++c) {
        h[c] = world[0] * worldToFrame[c] + world[1] * worldToFrame[4 + c] + world[2] * worldToFrame[8 + c] + worldToFrame[12 + c];
    }
    if (!(h[3] > 0.) || !std::isfinite(h[0] / h[3]) || !std::isfinite(h[1] / h[3])) {
        return false;
    }
    const double u = h[0] / h[3];
    const double v = h[1] / h[3];
    const double par = format.getPixelAspectRatio() > 0. ? format.getPixelAspectRatio() : 1.;
    (*canonical)[0] = (format.x1 + u * format.width()) * par;
    (*canonical)[1] = format.y1 + v * format.height();

    return true;
}

bool
CurveNetProject::cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error)
{
    bool named = false;
    if (!checkSource(&named, error)) {
        return false;
    }
    std::string scope;
    double fitMode = 0.;
    if (!readText(kCurveNetOperatorParamScope, &scope, error) || !readValue(kCurveNetProjectParamFitMode, &fitMode, error)) {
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
    const std::vector<std::string> scoped = matchCurveNames(scope, names);
    const std::set<std::string> inScope(scoped.begin(), scoped.end());

    std::vector<Triple> triples;
    std::map<std::string, std::size_t> tripleOfX;
    std::set<std::string> consumed;
    if (named) {
        for (std::size_t c = 0; c < input->curveCount(); ++c) {
            const CurveNetSampleSet::SampledCurve& curve = input->curve(c);
            if (!endsWith(curve.name(), "_x") || (inScope.count(curve.name()) == 0)) {
                continue;
            }
            Triple triple;
            triple.prefix = curve.name().substr(0, curve.name().size() - 2);
            triple.x = &curve;
            triple.y = input->find(triple.prefix + "_y");
            triple.z = input->find(triple.prefix + "_z");
            if (!triple.y || !triple.z || (tripleOfX.count(curve.name()) != 0)) {
                continue;
            }
            tripleOfX[curve.name()] = triples.size();
            consumed.insert(triple.prefix + "_y");
            consumed.insert(triple.prefix + "_z");
            consumed.insert(triple.prefix + "_depth");
            triples.push_back(triple);
        }
    }

    // Every frame a triple is sampled at, each read once.
    std::map<double, std::size_t> frameIndex;
    for (const Triple& triple : triples) {
        for (std::size_t i = 0; i < triple.x->sampleCount(); ++i) {
            frameIndex.insert(std::make_pair(triple.x->frameAtIndex((double)i), 0));
        }
    }
    std::vector<double> frames;
    frames.reserve(frameIndex.size());
    for (std::pair<const double, std::size_t>& entry : frameIndex) {
        entry.second = frames.size();
        frames.push_back(entry.first);
    }

    const Format format = projectFormat(getApp());
    const double par = format.getPixelAspectRatio() > 0. ? format.getPixelAspectRatio() : 1.;
    const double aspect = (format.height() > 0) ? format.width() * par / format.height() : 1.;
    const double fps = context.fps();
    std::vector<CameraAt> cameras(frames.size());
    if (!frames.empty()) {
        const FrameRead read = [&](std::size_t i, double frame, const ScenePayload& scene, const std::string& cameraPath, std::string* readError) {
            const SceneLoadSetPtr everything = SceneLoadSet::everything();
            std::string usedPath;
            std::array<double, 16> cameraToWorld;
            std::array<double, 16> cameraToFrame;
            if (!GeoCameraProjection::worldToFrame(scene, cameraPath, frame, fps, aspect, (int)fitMode, &cameras[i].worldToFrame, &usedPath, readError, everything) || !GeoCameraProjection::cameraMatrices(scene, cameraPath, frame, fps, aspect, (int)fitMode, &cameraToWorld, &cameraToFrame, &usedPath, readError, everything)) {
                *readError = "The camera does not read at frame " + std::to_string(frame) + ": " + *readError;

                return false;
            }
            const std::array<double, 3> back { cameraToWorld[8], cameraToWorld[9], cameraToWorld[10] };
            const double length = std::sqrt(back[0] * back[0] + back[1] * back[1] + back[2] * back[2]);
            for (int a = 0; a < 3; ++a) {
                cameras[i].position[a] = cameraToWorld[12 + a];
                // The camera looks down its -Z.
                cameras[i].forward[a] = (length > 0.) ? -back[a] / length : 0.;
            }

            return true;
        };
        if (!readCameraFrames(context, frames, read, error)) {
            return false;
        }
    }

    for (std::size_t c = 0; c < input->curveCount(); ++c) {
        if (context.isCancelled()) {
            return false;
        }
        const CurveNetSampleSet::SampledCurve& curve = input->curve(c);
        if (consumed.count(curve.name()) != 0) {
            continue;
        }
        const std::map<std::string, std::size_t>::const_iterator tripleAt = tripleOfX.find(curve.name());
        if (tripleAt == tripleOfX.end()) {
            CurveNetDescription description;
            if (!CurveNetOperator::describe(context, curve, &description) || !out->addCurve(std::move(description), error)) {
                return false;
            }
            continue;
        }

        const Triple& triple = triples[tripleAt->second];
        const std::size_t count = triple.x->sampleCount();
        std::vector<double> xs(count, 0.);
        std::vector<double> ys(count, 0.);
        std::vector<double> depths(count, 0.);
        std::vector<bool> inFront(count, false);
        std::size_t behind = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const double frame = triple.x->frameAtIndex((double)i);
            const CameraAt& camera = cameras[frameIndex[frame]];
            const std::array<double, 3> world { triple.x->samples()[i], triple.y->sample(frame), triple.z->sample(frame) };
            double depth = 0.;
            for (int a = 0; a < 3; ++a) {
                depth += (world[a] - camera.position[a]) * camera.forward[a];
            }
            depths[i] = depth;
            std::array<double, 2> canonical;
            if ((depth > 0.) && projectPoint(camera.worldToFrame, format, world, &canonical)) {
                xs[i] = canonical[0];
                ys[i] = canonical[1];
                inFront[i] = true;
            } else {
                ++behind;
            }
        }
        if (behind > 0) {
            // Held from the last sample in front, or the first one for those before it.
            std::size_t first = 0;
            while ((first < count) && !inFront[first]) {
                ++first;
            }
            for (std::size_t i = 0; i < count; ++i) {
                if (inFront[i] || (first == count)) {
                    continue;
                }
                const std::size_t from = (i < first) ? first : i - 1;
                xs[i] = xs[from];
                ys[i] = ys[from];
            }
            context.addWarning(triple.prefix + " is behind the camera at " + std::to_string(behind) + " of its " + std::to_string(count) + " samples, which hold the nearest position in front of it");
        }

        const std::pair<const char*, std::vector<double>*> outputs[] = {
            { "_x", &xs },
            { "_y", &ys },
            { "_depth", &depths },
        };
        for (const std::pair<const char*, std::vector<double>*>& output : outputs) {
            CurveNetDescription description = CurveNetOperator::describe(*triple.x);
            description.name = triple.prefix + output.first;
            description.samples = std::move(*output.second);
            CurveNetOperator::applyCurvePage(context.settings(), &description);
            if (!out->addCurve(std::move(description), error)) {
                return false;
            }
        }
    }

    return !context.isCancelled();
} // CurveNetProject::cook

void
registerCurveNetProjectPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(projectLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
