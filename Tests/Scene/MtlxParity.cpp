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

#include "MtlxParity.h"

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXPARITY_RESTORE_EMIT
#undef emit
#endif
#include <pxr/imaging/hdMtlx/hdMtlx.h>
#ifdef NATRON_MTLXPARITY_RESTORE_EMIT
#undef NATRON_MTLXPARITY_RESTORE_EMIT
#define emit
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iomanip>
#include <limits>
#include <list>
#include <sstream>

#include <MaterialXCore/Document.h>
#include <MaterialXCore/Node.h>
#include <MaterialXFormat/File.h>
#include <MaterialXFormat/Util.h>
#include <MaterialXFormat/XmlIo.h>
#include <MaterialXGenGlsl/GlslShaderGenerator.h>
#include <MaterialXGenShader/GenContext.h>
#include <MaterialXGenShader/Shader.h>
#include <MaterialXRender/Image.h>
#include <MaterialXRender/ImageHandler.h>
#include <MaterialXRender/ShaderRenderer.h>
#include <MaterialXRender/StbImageLoader.h>
#include <MaterialXRenderGlsl/GlslRenderer.h>

#include <QString>
#include <QTemporaryDir>

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"

// Declared here rather than through <X11/Xlib.h>, whose None, Bool and Status macros collide with
// names in Qt's and USD's headers.
extern "C" {
struct _XDisplay;
_XDisplay* XOpenDisplay(const char* name);
int XCloseDisplay(_XDisplay* display);
}

namespace mx = MaterialX;

NATRON_NAMESPACE_ENTER

namespace MtlxParity {
const char kParityCamera[] = "/Parity/Cam";

namespace {
    const char kGraphName[] = "NG_parity";
    const char kNodeName[] = "node";
    const char kValueOutput[] = "out";
    const char kEmissionOutput[] = "emission";
    const char kMaterialName[] = "ParityMaterial";

    int
    channelsOf(const std::string& type)
    {
        if ((type == "float") || (type == "integer") || (type == "boolean")) {
            return 1;
        }
        if (type == "vector2") {
            return 2;
        }
        if ((type == "color3") || (type == "vector3")) {
            return 3;
        }
        if ((type == "color4") || (type == "vector4")) {
            return 4;
        }

        return 0;
    }

    std::string
    formatFloat(float value)
    {
        std::ostringstream stream;
        stream << std::setprecision(9) << value;

        return stream.str();
    }

    mx::NodePtr
    convertNode(const mx::NodeGraphPtr& graph,
                const mx::NodePtr& from,
                const std::string& fromOutput,
                const std::string& fromType,
                const std::string& toType,
                const std::string& name)
    {
        // MaterialX has no convert from a multi-channel type to float, only extract.
        const bool extract = (toType == "float") && (channelsOf(fromType) > 1);
        mx::NodePtr convert = graph->addNode(extract ? "extract" : "convert", name, toType);
        mx::InputPtr in = convert->addInput("in", fromType);
        if (extract) {
            convert->setInputValue("index", 0);
        }
        in->setConnectedNode(from);
        if (!fromOutput.empty()) {
            in->setOutputString(fromOutput);
        }

        return convert;
    }

    // MaterialX has no convert between every pair of types; these go through an intermediate one.
    std::vector<std::string>
    conversionPath(const std::string& from,
                   const std::string& to)
    {
        std::vector<std::string> path;
        if (from == to) {
            return path;
        }
        if ((to == "float") && (channelsOf(from) > 1)) {
            path.push_back(to);

            return path;
        }
        if (((from == "integer") || (from == "boolean")) && (to != "float")) {
            path.push_back("float");
        } else if (((from == "vector2") || (from == "vector4")) && (to != "vector3")) {
            path.push_back("vector3");
        } else if ((from == "vector3") && (to == "color4")) {
            path.push_back("color3");
        }
        path.push_back(to);

        return path;
    }

    mx::NodePtr
    convertChain(const mx::NodeGraphPtr& graph,
                 const mx::NodePtr& from,
                 const std::string& fromOutput,
                 const std::string& fromType,
                 const std::string& to,
                 const std::string& prefix)
    {
        mx::NodePtr current = from;
        std::string output = fromOutput;
        std::string currentType = fromType;
        int step = 0;
        for (const std::string& type : conversionPath(fromType, to)) {
            current = convertNode(graph, current, output, currentType, type, prefix + "_convert" + std::to_string(step++));
            output.clear();
            currentType = type;
        }

        return current;
    }

    mx::NodePtr
    streamNode(const mx::NodeGraphPtr& graph,
               const Binding& binding,
               const std::string& inputType,
               const std::string& prefix)
    {
        mx::NodePtr stream;
        std::string type;
        if (binding.kind == Binding::ePosition) {
            type = "vector3";
            stream = graph->addNode("position", prefix + "_position", type);
            stream->setInputValue("space", std::string("object"));
        } else {
            type = "vector2";
            stream = graph->addNode("texcoord", prefix + "_texcoord", type);
            stream->setInputValue("index", 0);
        }
        if (binding.scale != 1.f) {
            mx::NodePtr scaled = graph->addNode("multiply", prefix + "_scaled", type);
            scaled->setConnectedNode("in1", stream);
            scaled->setInputValue("in2", binding.scale);
            stream = scaled;
        }

        mx::NodePtr converted = convertChain(graph, stream, std::string(), type, inputType, prefix);
        if (binding.offset != 0.f) {
            std::string offset;
            for (int c = 0; c < channelsOf(inputType); ++c) {
                offset += (c ? ", " : "") + formatFloat(binding.offset);
            }
            mx::NodePtr shifted = graph->addNode("add", prefix + "_offset", inputType);
            shifted->setConnectedNode("in1", converted);
            shifted->addInput("in2", inputType)->setValueString(offset);
            converted = shifted;
        }

        return converted;
    }

    struct BuiltCase {
        mx::DocumentPtr document;
        mx::OutputPtr value;
        int channels = 0;
    };

    bool
    buildCase(const mx::DocumentPtr& library,
              const Case& parityCase,
              bool card,
              BuiltCase* built,
              std::string* error)
    {
        const mx::NodeDefPtr nodeDef = library->getNodeDef(parityCase.nodeDef);
        if (!nodeDef) {
            *error = "no nodedef " + parityCase.nodeDef + " in the MaterialX libraries";

            return false;
        }
        std::string outputName = parityCase.output;
        const std::vector<mx::OutputPtr> outputs = nodeDef->getActiveOutputs();
        if (outputName.empty()) {
            if (outputs.size() != 1) {
                *error = parityCase.nodeDef + " has several outputs; the case must name one";

                return false;
            }
            outputName = outputs.front()->getName();
        }
        const mx::OutputPtr defOutput = nodeDef->getActiveOutput(outputName);
        if (!defOutput) {
            *error = parityCase.nodeDef + " has no output " + outputName;

            return false;
        }
        const std::string outputType = defOutput->getType();
        const int channels = channelsOf(outputType);
        if (channels == 0) {
            *error = parityCase.nodeDef + "'s output " + outputName + " is a " + outputType + ", which has no pixel values";

            return false;
        }

        mx::DocumentPtr document = mx::createDocument();
        document->setDataLibrary(library);
        mx::NodeGraphPtr graph = document->addNodeGraph(kGraphName);
        mx::NodePtr node = graph->addNodeInstance(nodeDef, kNodeName);
        for (std::map<std::string, Binding>::const_iterator it = parityCase.inputs.begin(); it != parityCase.inputs.end(); ++it) {
            const mx::InputPtr defInput = nodeDef->getActiveInput(it->first);
            if (!defInput) {
                *error = parityCase.nodeDef + " has no input " + it->first;

                return false;
            }
            mx::InputPtr input = node->addInputFromNodeDef(it->first);
            if (it->second.kind == Binding::eConstant) {
                input->setValueString(it->second.value);
            } else {
                input->setConnectedNode(streamNode(graph, it->second, defInput->getType(), it->first));
            }
        }

        const bool multiOutput = (outputs.size() > 1);
        const std::string valueType = ((outputType == "integer") || (outputType == "boolean")) ? std::string("float") : outputType;
        mx::NodePtr valueSource = convertChain(graph, node, multiOutput ? outputName : std::string(), outputType, valueType, "value");
        mx::OutputPtr value = graph->addOutput(kValueOutput, valueType);
        value->setConnectedNode(valueSource);
        if (multiOutput && (valueSource == node)) {
            value->setOutputString(outputName);
        }

        if (card) {
            mx::NodePtr emissionSource = convertChain(graph, valueSource, (multiOutput && (valueSource == node)) ? outputName : std::string(), valueType, "color3", "emission");
            mx::OutputPtr emission = graph->addOutput(kEmissionOutput, "color3");
            emission->setConnectedNode(emissionSource);
            if (multiOutput && (emissionSource == node)) {
                emission->setOutputString(outputName);
            }
            mx::NodePtr unlit = document->addNode("surface_unlit", "ParityUnlit", "surfaceshader");
            mx::InputPtr emissionColor = unlit->addInput("emission_color", "color3");
            emissionColor->setNodeGraphString(kGraphName);
            emissionColor->setOutputString(kEmissionOutput);
            document->addMaterialNode(kMaterialName, unlit);
        }

        std::string message;
        if (!document->validate(&message)) {
            *error = "invalid MaterialX document for " + parityCase.nodeDef + ": " + message;

            return false;
        }
        built->document = document;
        built->value = value;
        built->channels = channels;

        return true;
    }
} // anonymous namespace

Binding
Binding::constant(const std::string& valueString)
{
    Binding binding;
    binding.kind = eConstant;
    binding.value = valueString;

    return binding;
}

Binding
Binding::position(float scale)
{
    Binding binding;
    binding.kind = ePosition;
    binding.scale = scale;

    return binding;
}

Binding
Binding::texcoord(float scale, float offset)
{
    Binding binding;
    binding.kind = eTexcoord;
    binding.scale = scale;
    binding.offset = offset;

    return binding;
}

std::string
describe(const Comparison& comparison)
{
    if (!comparison.error.empty()) {
        return comparison.error;
    }
    std::ostringstream stream;
    stream << comparison.pixelsOver << " pixels beyond the tolerance, largest difference " << comparison.maxAbsDiff << " at (" << comparison.x << ", " << comparison.y << ") channel " << comparison.channel << ": reference " << comparison.reference << ", candidate " << comparison.candidate;
    const struct {
        const char* name;
        const float* values;
        int count;
    } pixels[] = { { "reference", comparison.referencePixel, comparison.referenceChannels }, { "candidate", comparison.candidatePixel, comparison.candidateChannels } };
    for (const auto& pixel : pixels) {
        stream << "; " << pixel.name << " pixel (";
        for (int c = 0; c < pixel.count; ++c) {
            stream << (c ? ", " : "") << pixel.values[c];
        }
        stream << ")";
    }

    return stream.str();
}

Comparison
compareImages(const Image& reference,
              const Image& candidate,
              int channels,
              double tolerance,
              int strayPixels)
{
    Comparison result;
    if (reference.pixels.empty() || candidate.pixels.empty()) {
        result.error = "an image to compare is empty";

        return result;
    }
    if ((reference.width != candidate.width) || (reference.height != candidate.height)) {
        std::ostringstream stream;
        stream << "the reference is " << reference.width << "x" << reference.height << ", the candidate " << candidate.width << "x" << candidate.height;
        result.error = stream.str();

        return result;
    }
    if ((channels < 1) || (channels > reference.channels) || (channels > candidate.channels)) {
        std::ostringstream stream;
        stream << "cannot compare " << channels << " channels of images with " << reference.channels << " and " << candidate.channels;
        result.error = stream.str();

        return result;
    }
    for (int y = 0; y < reference.height; ++y) {
        for (int x = 0; x < reference.width; ++x) {
            bool over = false;
            for (int c = 0; c < channels; ++c) {
                const float r = reference.at(x, y, c);
                const float k = candidate.at(x, y, c);
                double diff = std::fabs((double)r - (double)k);
                if (std::isnan(r) || std::isnan(k)) {
                    diff = (std::isnan(r) && std::isnan(k)) ? 0. : std::numeric_limits<double>::infinity();
                }
                over = over || !(diff <= tolerance);
                if ((diff > result.maxAbsDiff) || ((x == 0) && (y == 0) && (c == 0))) {
                    result.maxAbsDiff = diff;
                    result.x = x;
                    result.y = y;
                    result.channel = c;
                    result.reference = r;
                    result.candidate = k;
                }
            }
            result.pixelsOver += over ? 1 : 0;
        }
    }
    result.referenceChannels = std::min(reference.channels, 4);
    result.candidateChannels = std::min(candidate.channels, 4);
    for (int c = 0; c < result.referenceChannels; ++c) {
        result.referencePixel[c] = reference.at(result.x, result.y, c);
    }
    for (int c = 0; c < result.candidateChannels; ++c) {
        result.candidatePixel[c] = candidate.at(result.x, result.y, c);
    }
    result.ok = (result.pixelsOver <= strayPixels);

    return result;
}

double
Tolerances::of(const std::string& nodeDef) const
{
    std::map<std::string, double>::const_iterator it = perNode.find(nodeDef);

    return (it == perNode.end()) ? fallback : it->second;
}

int
Tolerances::strayPixelsOf(const std::string& nodeDef) const
{
    std::map<std::string, int>::const_iterator it = strayPixels.find(nodeDef);

    return (it == strayPixels.end()) ? 0 : it->second;
}

struct ReferenceEvaluator::Implementation {
    mx::DocumentPtr library;
    mx::FileSearchPath sourcePaths;
    std::string libraryError;
    mx::ShaderGeneratorPtr generator;
    mx::GlslRendererPtr renderer;
    std::string contextError;
    bool probed = false;
};

ReferenceEvaluator::ReferenceEvaluator()
    : _imp(new Implementation)
{
    _imp->library = mx::createDocument();
    _imp->generator = mx::GlslShaderGenerator::create();
    const mx::FileSearchPath libraryPaths = PXR_NS::HdMtlxSearchPaths();
    for (const mx::FilePath& path : libraryPaths) {
        _imp->sourcePaths.append(path);
        // Generated code includes library sources by "libraries/..."-prefixed paths, so the
        // directory holding "libraries" must be searched as well as "libraries" itself.
        _imp->sourcePaths.append(path.getParentPath());
    }
    try {
        mx::loadLibraries(mx::FilePathVec(), libraryPaths, _imp->library);
    } catch (const std::exception& e) {
        _imp->libraryError = std::string("cannot load the MaterialX libraries: ") + e.what();
    }
    if (_imp->libraryError.empty() && _imp->library->getNodeDefs().empty()) {
        _imp->libraryError = "no MaterialX nodedefs on USD's MaterialX search path";
    }
}

ReferenceEvaluator::~ReferenceEvaluator()
{
}

bool
ReferenceEvaluator::available(std::string* error)
{
    if (!_imp->probed) {
        _imp->probed = true;
        const char* name = std::getenv("DISPLAY");
        _XDisplay* display = XOpenDisplay(nullptr);
        if (!display) {
            _imp->contextError = std::string("no X display to make a GLX context on (DISPLAY=") + (name ? name : "") + ")";
        } else {
            XCloseDisplay(display);
            try {
                mx::GlslRendererPtr renderer = mx::GlslRenderer::create(64, 64, mx::Image::BaseType::FLOAT);
                renderer->initialize();
                if (renderer->getFramebuffer()) {
                    renderer->setImageHandler(mx::ImageHandler::create(mx::StbImageLoader::create()));
                    _imp->renderer = renderer;
                } else {
                    _imp->contextError = "MaterialX could not make its GLX context current";
                }
            } catch (const std::exception& e) {
                _imp->contextError = std::string("MaterialX could not make a GLX context: ") + e.what();
            }
        }
    }
    if (!_imp->renderer && error) {
        *error = _imp->contextError;
    }

    return bool(_imp->renderer);
}

bool
ReferenceEvaluator::evaluate(const Case& parityCase,
                             Image* out,
                             std::string* error)
{
    std::string ignored;
    std::string& message = error ? *error : ignored;
    *out = Image();
    if (!_imp->libraryError.empty()) {
        message = _imp->libraryError;

        return false;
    }
    if (!available(&message)) {
        return false;
    }
    const Grid& grid = parityCase.grid;
    if ((grid.width < 1) || (grid.height < 1)) {
        message = "the grid is empty";

        return false;
    }
    BuiltCase built;
    if (!buildCase(_imp->library, parityCase, false, &built, &message)) {
        return false;
    }
    try {
        mx::GenContext context(_imp->generator);
        context.registerSourceCodeSearchPath(_imp->sourcePaths);
        mx::ShaderPtr shader = _imp->generator->generate("MtlxParity", built.value, context);
        if (!shader) {
            message = "MaterialX generated no GLSL for " + parityCase.nodeDef;

            return false;
        }
        _imp->renderer->setSize((unsigned int)grid.width, (unsigned int)grid.height);
        _imp->renderer->createProgram(shader);
        _imp->renderer->renderTextureSpace(mx::Vector2(grid.uvMin[0], grid.uvMin[1]), mx::Vector2(grid.uvMax[0], grid.uvMax[1]));
        mx::ImagePtr image = _imp->renderer->captureImage();
        if (!image || ((int)image->getWidth() != grid.width) || ((int)image->getHeight() != grid.height)) {
            message = "MaterialX's framebuffer is not the size of the grid";

            return false;
        }
        out->width = grid.width;
        out->height = grid.height;
        out->channels = built.channels;
        out->pixels.reserve((std::size_t)grid.width * (std::size_t)grid.height * (std::size_t)built.channels);
        for (int y = 0; y < grid.height; ++y) {
            for (int x = 0; x < grid.width; ++x) {
                const mx::Color4 texel = image->getTexelColor((unsigned int)x, (unsigned int)y);
                for (int c = 0; c < built.channels; ++c) {
                    out->pixels.push_back(texel[(std::size_t)c]);
                }
            }
        }
    } catch (const mx::ExceptionRenderError& e) {
        message = std::string("MaterialX's GLSL render of ") + parityCase.nodeDef + " failed: " + e.what();
        for (const std::string& line : e.errorLog()) {
            message += "\n" + line;
        }
        *out = Image();

        return false;
    } catch (const std::exception& e) {
        message = std::string("MaterialX's GLSL render of ") + parityCase.nodeDef + " failed: " + e.what();
        *out = Image();

        return false;
    }

    return true;
}

bool
ReferenceEvaluator::writeCardScene(const Case& parityCase,
                                   const std::string& directory,
                                   std::string* usdaPath,
                                   std::string* error)
{
    std::string ignored;
    std::string& message = error ? *error : ignored;
    if (!_imp->libraryError.empty()) {
        message = _imp->libraryError;

        return false;
    }
    BuiltCase built;
    if (!buildCase(_imp->library, parityCase, true, &built, &message)) {
        return false;
    }
    const std::string mtlxPath = directory + "/parity.mtlx";
    const std::string scenePath = directory + "/parity.usda";
    try {
        mx::writeToXmlFile(built.document, mx::FilePath(mtlxPath));
    } catch (const std::exception& e) {
        message = "cannot write " + mtlxPath + ": " + e.what();

        return false;
    }

    const Grid& grid = parityCase.grid;
    const std::string u0 = formatFloat(grid.uvMin[0]);
    const std::string v0 = formatFloat(grid.uvMin[1]);
    const std::string u1 = formatFloat(grid.uvMax[0]);
    const std::string v1 = formatFloat(grid.uvMax[1]);
    std::ofstream scene(scenePath.c_str());
    // An orthographic aperture is in tenths of a scene unit, so 20 frames the card's 2 units.
    scene << "#usda 1.0\n"
          << "(\n"
          << "    defaultPrim = \"Parity\"\n"
          << "    metersPerUnit = 1\n"
          << "    upAxis = \"Y\"\n"
          << ")\n"
          << "\n"
          << "def Xform \"Parity\"\n"
          << "{\n"
          << "    def Camera \"Cam\"\n"
          << "    {\n"
          << "        token projection = \"orthographic\"\n"
          << "        float horizontalAperture = 20\n"
          << "        float verticalAperture = 20\n"
          << "        float2 clippingRange = (0.1, 100)\n"
          << "        double3 xformOp:translate = (0, 0, 10)\n"
          << "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
          << "    }\n"
          << "\n"
          << "    def Mesh \"Card\" (\n"
          << "        prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
          << "    )\n"
          << "    {\n"
          << "        int[] faceVertexCounts = [4]\n"
          << "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
          << "        point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]\n"
          << "        normal3f[] normals = [(0, 0, 1), (0, 0, 1), (0, 0, 1), (0, 0, 1)] (\n"
          << "            interpolation = \"vertex\"\n"
          << "        )\n"
          << "        texCoord2f[] primvars:st = [(" << u0 << ", " << v0 << "), (" << u1 << ", " << v0 << "), (" << u1 << ", " << v1 << "), (" << u0 << ", " << v1 << ")] (\n"
          << "            interpolation = \"vertex\"\n"
          << "        )\n"
          << "        uniform token subdivisionScheme = \"none\"\n"
          << "        rel material:binding = </MaterialX/Materials/" << kMaterialName << ">\n"
          << "    }\n"
          << "}\n"
          << "\n"
          << "def Scope \"MaterialX\" (\n"
          << "    references = @./parity.mtlx@</MaterialX>\n"
          << ")\n"
          << "{\n"
          << "}\n";
    scene.close();
    if (!scene) {
        message = "cannot write " + scenePath;

        return false;
    }
    if (usdaPath) {
        *usdaPath = scenePath;
    }

    return true;
}

bool
renderCard(ReferenceEvaluator& evaluator,
           const AppInstancePtr& app,
           const Case& parityCase,
           const std::string& rendererId,
           Image* out,
           std::string* error)
{
    std::string ignored;
    std::string& message = error ? *error : ignored;
    *out = Image();
    if (!app) {
        message = "no app to render the card in";

        return false;
    }
    QTemporaryDir directory;
    if (!directory.isValid()) {
        message = "cannot make a directory for the card scene";

        return false;
    }
    std::string scenePath;
    if (!evaluator.writeCardScene(parityCase, directory.path().toStdString(), &scenePath, &message)) {
        return false;
    }

    const NodeCollectionPtr project = app->getProject();
    CreateNodeArgs readArgs(PLUGINID_NATRON_USDREAD, project);
    CreateNodeArgs settingsArgs(PLUGINID_NATRON_USDRENDERSETTINGS, project);
    CreateNodeArgs renderArgs(PLUGINID_NATRON_USDRENDER, project);
    NodePtr read = app->createNode(readArgs);
    NodePtr settings = app->createNode(settingsArgs);
    NodePtr render = app->createNode(renderArgs);
    if (!read || !settings || !render) {
        message = "a 3D node is not registered";

        return false;
    }
    KnobFile* file = dynamic_cast<KnobFile*>(read->getKnobByName(kUSDReadParamFile).get());
    KnobChoice* renderer = dynamic_cast<KnobChoice*>(render->getKnobByName(kUSDRenderParamRenderer).get());
    if (!file || !renderer) {
        message = "USDRead has no file knob or USDRender no Renderer menu";

        return false;
    }
    file->setValue(scenePath);
    if (!rendererId.empty()) {
        const std::vector<ChoiceOption> entries = renderer->getEntries_mt_safe();
        bool found = false;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].id == rendererId) {
                renderer->setValue((int)i);
                found = true;
                break;
            }
        }
        if (!found) {
            message = "the Renderer menu has no " + rendererId;

            return false;
        }
    }
    if (!NodeCollection::connectNodes(0, read, settings) || !NodeCollection::connectNodes(0, settings, render)) {
        message = "cannot connect USDRead -> USDRenderSettings -> USDRender";

        return false;
    }
    const Grid& grid = parityCase.grid;
    if (!RenderSettingsTestUtils::configure(settings, kParityCamera, grid.width, grid.height)) {
        message = "cannot configure USDRenderSettings";

        return false;
    }

    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    if (!renderNodePlanesDirect(render, 1., ViewIdx(0), 0, RectI(0, 0, grid.width, grid.height), layers, &planes, &message)) {
        return false;
    }
    const std::size_t expected = (std::size_t)grid.width * (std::size_t)grid.height * 4;
    if ((planes.size() != 1) || (planes[0].pixels.size() != expected)) {
        message = "USDRender's RGBA plane is not the size of the grid";

        return false;
    }
    out->width = grid.width;
    out->height = grid.height;
    out->channels = 4;
    out->pixels = planes[0].pixels;

    return true;
}

Comparison
compareThroughUSDRender(ReferenceEvaluator& evaluator,
                        const AppInstancePtr& app,
                        const Case& parityCase,
                        const std::string& rendererId,
                        const Tolerances& tolerances)
{
    Comparison result;
    Image reference;
    if (!evaluator.evaluate(parityCase, &reference, &result.error)) {
        result.error = "reference: " + result.error;

        return result;
    }
    Image candidate;
    if (!renderCard(evaluator, app, parityCase, rendererId, &candidate, &result.error)) {
        result.error = "USDRender: " + result.error;

        return result;
    }
    if (tolerances.negativeShownAsZero) {
        for (float& value : reference.pixels) {
            value = std::max(value, 0.f);
        }
    }
    const int channels = (reference.channels < 3) ? reference.channels : 3;

    return compareImages(reference, candidate, channels, tolerances.of(parityCase.nodeDef), tolerances.strayPixelsOf(parityCase.nodeDef));
}
} // namespace MtlxParity

NATRON_NAMESPACE_EXIT
