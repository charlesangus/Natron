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

#include "GeoTexturePaint.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <set>
#include <system_error>
#include <thread>

#include <QObject>
#include <QString>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/ContentHasher.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/Nodes/Metadata/EffectMetadata.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/Scene/GeoPaintMeshSource.h"
#include "Engine/Nodes/Scene/PaintMeshSource.h"
#include "Engine/Nodes/Scene/PaintThroughProjection.h"
#include "Engine/Nodes/Scene/SceneRaster.h"
#include "Engine/Nodes/Scene/TexturePaintBasePrivate.h"
#include "Engine/Nodes/Scene/USDTexturePaintCache.h"
#include "Engine/Nodes/Scene/USDTexturePaintThroughView.h"
#include "Engine/Nodes/Scene/USDTexturePaintView.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RenderContext.h"

NATRON_NAMESPACE_ENTER

namespace {
const char kBaseFilePrefix[] = "base_";

// One row of image over [x1, x2) as 4 premultiplied floats per pixel.
template <typename PIX>
void
copyBaseRow(const Image::ReadAccess& access,
            int x1,
            int x2,
            int y,
            int numComps,
            float scale,
            float* row)
{
    for (int x = x1; x < x2; ++x, row += 4) {
        const PIX* pix = reinterpret_cast<const PIX*>(access.pixelAt(x, y));
        if (!pix) {
            row[0] = row[1] = row[2] = row[3] = 0.f;
            continue;
        }
        switch (numComps) {
        case 1:
            row[0] = row[1] = row[2] = row[3] = pix[0] * scale;
            break;
        case 2:
            row[0] = pix[0] * scale;
            row[1] = pix[1] * scale;
            row[2] = 0.f;
            row[3] = 1.f;
            break;
        case 3:
            row[0] = pix[0] * scale;
            row[1] = pix[1] * scale;
            row[2] = pix[2] * scale;
            row[3] = 1.f;
            break;
        default:
            row[0] = pix[0] * scale;
            row[1] = pix[1] * scale;
            row[2] = pix[2] * scale;
            row[3] = pix[3] * scale;
            break;
        }
    }
}

// The tile a base file of directory is of, from its name base_<key>.<tile>.exr; 0 for any other file.
int
baseFileTile(const std::string& name)
{
    const std::size_t prefix = sizeof(kBaseFilePrefix) - 1;
    if ((name.compare(0, prefix, kBaseFilePrefix) != 0) || (name.size() < prefix + 16 + 1 + 4 + 4)) {
        return 0;
    }
    const std::string ext = ".exr";
    if (name.compare(name.size() - ext.size(), ext.size(), ext) != 0) {
        return 0;
    }
    const std::size_t dot = prefix + 16;
    if (name[dot] != '.') {
        return 0;
    }
    const std::string digits = name.substr(dot + 1, name.size() - ext.size() - dot - 1);
    if ((digits.size() != 4) || !std::all_of(digits.begin(), digits.end(), [](char c) { return (c >= '0') && (c <= '9'); })) {
        return 0;
    }

    return std::stoi(digits);
}
} // anon namespace

GeoTexturePaint::GeoTexturePaint(NodePtr node)
    : TexturePaintBase(node)
{
}

GeoTexturePaint::~GeoTexturePaint()
{
    closePaintPrepare();
}

const NodeSpec*
GeoTexturePaint::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

std::string
GeoTexturePaint::sessionViewPluginId() const
{
    return PLUGINID_NATRON_GEOTEXTUREPAINTVIEW;
}

std::string
GeoTexturePaint::throughViewPluginId() const
{
    return PLUGINID_NATRON_GEOTEXTUREPAINTTHROUGHVIEW;
}

void
GeoTexturePaint::initializeSourceKnobs(const KnobPagePtr& page)
{
    KnobStringPtr group = createKnob<KnobString>(tr("Group"));
    group->setName(kGeoTexturePaintParamGroup);
    group->setHintToolTip(tr("The primitives to paint on: primitive numbers and ranges (0-10, 0-20:2), group names or "
                             "globs, * for everything, @attribute comparisons (@P.x<0), and the prefixes ! (everything "
                             "the term does not select) and ^ (remove the term's primitives). Blank means every "
                             "primitive. Every selected primitive must be a polygon with uv. All of them share one "
                             "UDIM texture set, so their UV layouts should not overlap.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;
}

void
GeoTexturePaint::initializeBaseKnobs(const KnobPagePtr& /*page*/)
{
}

void
GeoTexturePaint::initializeBasePaths(const std::string& /*name*/)
{
}

std::string
GeoTexturePaint::getGroup() const
{
    const KnobStringPtr group = _group.lock();

    return group ? group->getValue() : std::string();
}

bool
GeoTexturePaint::getSceneDisplaySource(double time,
                                       ViewIdx view,
                                       SceneDisplaySource* source) const
{
    source->sceneInput = meshInput();
    source->camera = nullptr;
    OutputBinding binding;
    binding.primitiveGroup = getGroup();
    static const char* const kBound[] = { kTexturePaintPurposeDiffuseColor, "roughness", "metallic", "normal", "emissiveColor" };
    for (const std::pair<std::string, std::string>& purpose : getPlanePurposes(time, view)) {
        if (std::find(std::begin(kBound), std::end(kBound), purpose.second) != std::end(kBound)) {
            binding.textures.push_back(OutputBinding::Texture { purpose.first, purpose.second });
        }
    }
    source->bindOutput = binding;

    return true;
}

std::string
GeoTexturePaint::getPrimPatternExpression() const
{
    return getGroup();
}

std::vector<KnobIPtr>
GeoTexturePaint::getSourceKnobs() const
{
    return { _group.lock() };
}

std::string
GeoTexturePaint::getUvPrimvar() const
{
    // GeoPaintMeshSource reads the `uv` attribute under the name GeoToUSD gives it.
    return "st";
}

bool
GeoTexturePaint::openMeshSource(const EffectInstancePtr& input,
                                double time,
                                ViewIdx view,
                                double fps,
                                const std::string& pattern,
                                const std::string& stName,
                                std::shared_ptr<const PaintMeshSource>* source,
                                std::string* error) const
{
    return PaintMeshSource::open(input, time, view, pattern, PXR_NS::TfToken(stName), fps, source, error, getInput(kGeoTexturePaintInputCamera));
}

std::vector<std::string>
GeoTexturePaint::getBaseFiles() const
{
    return std::vector<std::string>();
}

std::vector<KnobStringPtr>
GeoTexturePaint::getBaseRecordKnobs() const
{
    return std::vector<KnobStringPtr>();
}

std::vector<KnobOutputFilePtr>
GeoTexturePaint::getBasePathKnobs() const
{
    return std::vector<KnobOutputFilePtr>();
}

U64
GeoTexturePaint::getBaseHash() const
{
    ContentHasher hasher;
    const NodePtr node = getNode();

    for (int inputNb : { kGeoTexturePaintInputBase, kGeoTexturePaintInputCamera }) {
        const NodePtr input = node ? node->getInput(inputNb) : NodePtr();
        hasher.appendI64(inputNb);
        hasher.appendU64(input ? input->getHashValue() : 0);
    }

    return hasher.finalize();
}

U64
GeoTexturePaint::getBaseKey(int tile,
                            double time) const
{
    ContentHasher hasher;
    const NodePtr node = getNode();

    for (int inputNb : { kGeoTexturePaintInputGeometry, kGeoTexturePaintInputBase }) {
        const NodePtr input = node ? node->getInput(inputNb) : NodePtr();
        hasher.appendI64(inputNb);
        hasher.appendU64(input ? input->getHashValue() : 0);
    }
    const KnobStringPtr group = _group.lock();
    hasher.appendU64(group ? group->getContentHash() : 0);
    hasher.appendI64(tile);
    hasher.appendI64(getTileResolution());
    hasher.appendDouble(time);

    return hasher.finalize();
}

std::string
GeoTexturePaint::baseFileName(const std::string& directory,
                              U64 key,
                              int tile)
{
    char name[64];
    std::snprintf(name, sizeof(name), "%s%016" PRIx64 ".%d.exr", kBaseFilePrefix, (std::uint64_t)key, tile);

    return (std::filesystem::path(directory) / name).string();
}

std::string
GeoTexturePaint::getBasePath(const std::string& purpose,
                             int tile,
                             double time) const
{
    return getFrameBasePath(purpose, tile, getTextureTime(time));
}

std::string
GeoTexturePaint::getFrameBasePath(const std::string& purpose,
                                  int tile,
                                  double frame) const
{
    if (purpose != kTexturePaintPurposeDiffuseColor) {
        return std::string();
    }
    std::string directory;
    std::string ignored;
    if (!getTileDirectory(&directory, &ignored)) {
        return std::string();
    }
    const std::string path = baseFileName(directory, getBaseKey(tile, frame), tile);
    std::error_code ec;

    return std::filesystem::is_regular_file(path, ec) ? path : std::string();
}

std::string
GeoTexturePaint::getViewBaseFiles(double time) const
{
    std::set<int> tiles;
    const std::vector<int> baked = getBakedOutputTiles();

    tiles.insert(baked.begin(), baked.end());
    std::string directory;
    std::string ignored;
    if (getTileDirectory(&directory, &ignored)) {
        std::error_code ec;
        for (std::filesystem::directory_iterator it(directory, ec), end; !ec && (it != end); it.increment(ec)) {
            const int tile = baseFileTile(it->path().filename().string());
            if (tile) {
                tiles.insert(tile);
            }
        }
    }

    std::string lines;
    for (int tile : tiles) {
        const std::string path = getViewBasePath(kTexturePaintPurposeDiffuseColor, tile, time);
        if (!path.empty()) {
            lines += std::to_string(tile) + "\t" + std::to_string(TexturePaintShared::fileStamp(path)) + "\t" + path + "\n";
        }
    }

    return lines;
}

bool
GeoTexturePaint::prepareBase(int tile,
                             double time,
                             ViewIdx view,
                             const std::function<bool()>& cancelled,
                             std::string* warning,
                             std::string* error)
{
    return prepareFrameBase(tile, getTextureTime(time), view, cancelled, warning, error);
}

bool
GeoTexturePaint::prepareFrameBase(int tile,
                                  double frame,
                                  ViewIdx view,
                                  const std::function<bool()>& cancelled,
                                  std::string* warning,
                                  std::string* error)
{
    const std::function<bool()> isCancelled = [&cancelled]() {
        return cancelled && cancelled();
    };
    const double textureTime = frame;
    std::string directory;

    if (!getTileDirectory(&directory, error)) {
        return false;
    }
    const U64 key = getBaseKey(tile, textureTime);
    const std::string path = baseFileName(directory, key, tile);
    const int size = getTileResolution();

    std::unique_lock<std::mutex> lock(_baseMutex, std::defer_lock);
    while (!lock.try_lock()) {
        if (isCancelled()) {
            error->clear();

            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const std::map<U64, std::string>::const_iterator known = _baseWithoutFile.find(key);
    if (known != _baseWithoutFile.end()) {
        *warning = known->second;

        return true;
    }
    std::string note;
    std::error_code ec;
    if (std::filesystem::is_regular_file(path, ec) && USDTexturePaintCache::readTileNote(path, size, &note)) {
        *warning = note;

        return true;
    }

    std::vector<float> rgba;
    std::string baseWarning;
    const NodePtr node = getNode();
    const NodePtr baseNode = resolveDisabledNode(node ? node->getInput(kGeoTexturePaintInputBase) : NodePtr(), textureTime);
    if (baseNode) {
        if (!renderBaseImage(baseNode, tile, textureTime, view, isCancelled, &rgba, &baseWarning, error)) {
            return false;
        }
    } else if (!rasterizeCd(tile, textureTime, view, isCancelled, &rgba, error)) {
        return false;
    }
    if (isCancelled()) {
        error->clear();

        return false;
    }
    *warning = baseWarning;
    if (rgba.empty()) {
        // Bounded: each entry is a key nothing will ask for once the inputs change.
        if (_baseWithoutFile.size() >= 4096) {
            _baseWithoutFile.clear();
        }
        _baseWithoutFile[key] = baseWarning;

        return true;
    }
    // A Static texture has one base per tile; an Animated one keeps a base per frame. The bases
    // of other frames a Static texture clones from are not its base, so they remove nothing.
    if ((getTextureMode() != eTextureModeAnimated) && (frame == getTextureTime(frame))) {
        std::vector<std::filesystem::path> stale;
        for (std::filesystem::directory_iterator it(directory, ec), end; !ec && (it != end); it.increment(ec)) {
            if ((baseFileTile(it->path().filename().string()) == tile) && (it->path().string() != path)) {
                stale.push_back(it->path());
            }
        }
        for (const std::filesystem::path& file : stale) {
            std::error_code removeError;
            std::filesystem::remove(file, removeError);
        }
    }

    return USDTexturePaintCache::writeTile(path, size, rgba, baseWarning, error);
} // GeoTexturePaint::prepareBase

bool
GeoTexturePaint::renderBaseImage(const NodePtr& baseNode,
                                 int tile,
                                 double time,
                                 ViewIdx view,
                                 const std::function<bool()>& cancelled,
                                 std::vector<float>* rgba,
                                 std::string* warning,
                                 std::string* error) const
{
    const EffectInstancePtr effect = baseNode->getEffectInstance();
    if (!effect) {
        return true;
    }
    std::vector<int> tiles;
    const ImageMetadata metadata = getEffectOutputMetadata(effect, time, ViewIdx(0));
    const ImageMetadata::Value* declared = metadata.find(kNatronMetadataKeyUdimTiles);
    if (declared) {
        std::string parseError;
        if (!parseUdimTiles(*declared, &tiles, &parseError)) {
            *error = tr("The UDIM tiles the Base image declares cannot be read: %1").arg(QString::fromStdString(parseError)).toStdString();

            return false;
        }
    } else {
        tiles.push_back(1001);
    }
    if (std::find(tiles.begin(), tiles.end(), tile) == tiles.end()) {
        *warning = (declared ? tr("The Base image declares no UDIM tile %1, so that tile has no base.").arg(tile)
                             : tr("The Base image declares no UDIM tiles, so it is the base of tile 1001 only and tile %1 has none.").arg(tile))
                       .toStdString();

        return true;
    }

    const RenderContextPtr context = declared ? RenderContext::Builder().set(RenderContextName::udimTile(), RenderContextValue(std::int64_t(tile))).build() : RenderContextPtr();
    RectI format;
    RectI window;
    bool hasFormat;
    {
        ActionContextScope underTile((bool)context, context);
        hasFormat = getNodeImageWindow(baseNode, time, view, &format, &window);
    }
    if (!hasFormat || format.isNull()) {
        *error = tr("The Base image has no format for UDIM tile %1.").arg(tile).toStdString();

        return false;
    }
    // A tile spans its format exactly: texture coordinates pick the tile, so no overscan is read.
    window = format;

    const AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    std::atomic<bool> finished(false);
    bool rendered = false;
    ImagePtr image;
    RectI rect;
    // renderNodeImageOverWindow() resets the thread's render state, which a render thread still needs.
    std::thread worker([&]() {
        rendered = renderNodeImageOverWindow(baseNode, time, view, ImageLayerDesc::getRGBAComponents(), window, &image, &rect, context, abortInfo);
        finished = true;
    });
    bool stopped = false;
    while (!finished.load()) {
        if (cancelled()) {
            abortInfo->setAborted();
            stopped = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    worker.join();
    if (stopped || cancelled()) {
        error->clear();

        return false;
    }
    if (!rendered) {
        *error = tr("The Base image could not be rendered for UDIM tile %1.").arg(tile).toStdString();

        return false;
    }

    const int w = window.width();
    const int h = window.height();
    std::vector<float> pixels((std::size_t)w * h * 4, 0.f);
    if (image) {
        const RectI inside = rect.intersect(window);
        if (!inside.isNull()) {
            const int numComps = (int)image->getComponentsCount();
            Image::ReadAccess access(image.get());
            for (int y = inside.y1; y < inside.y2; ++y) {
                float* row = pixels.data() + ((std::size_t)(y - window.y1) * w + (inside.x1 - window.x1)) * 4;
                switch (image->getBitDepth()) {
                case eImageBitDepthByte:
                    copyBaseRow<unsigned char>(access, inside.x1, inside.x2, y, numComps, 1.f / 255.f, row);
                    break;
                case eImageBitDepthShort:
                    copyBaseRow<unsigned short>(access, inside.x1, inside.x2, y, numComps, 1.f / 65535.f, row);
                    break;
                case eImageBitDepthFloat:
                    copyBaseRow<float>(access, inside.x1, inside.x2, y, numComps, 1.f, row);
                    break;
                default:
                    *error = tr("The Base image has a bit depth that cannot be read.").toStdString();

                    return false;
                }
            }
        }
    }

    const int size = getTileResolution();
    rgba->assign((std::size_t)size * size * 4, 0.f);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            PaintThrough::sampleBilinear(pixels.data(), w, h, (x + 0.5f) / size, (y + 0.5f) / size, rgba->data() + ((std::size_t)y * size + x) * 4);
        }
    }

    return true;
} // GeoTexturePaint::renderBaseImage

bool
GeoTexturePaint::rasterizeCd(int tile,
                             double time,
                             ViewIdx view,
                             const std::function<bool()>& cancelled,
                             std::vector<float>* rgba,
                             std::string* error) const
{
    AppInstancePtr app = getApp();
    const double fps = (app && app->getProject()) ? app->getProject()->getProjectFrameRate() : 24.;
    std::shared_ptr<const PaintMeshSource> source;

    if (!openMeshSource(getInput(kGeoTexturePaintInputGeometry), time, view, fps, getGroup(), getUvPrimvar(), &source, error)) {
        return false;
    }
    const std::shared_ptr<const GeoPaintMeshSource> geo = std::dynamic_pointer_cast<const GeoPaintMeshSource>(source);
    if (!geo || !geo->hasCd()) {
        return true;
    }
    const int size = getTileResolution();
    rgba->assign((std::size_t)size * size * 4, 0.f);
    for (std::size_t i = 0; i < geo->targets().size(); ++i) {
        if (cancelled()) {
            error->clear();

            return false;
        }
        std::shared_ptr<const SceneRaster::TriangulatedMesh> mesh;
        if (!geo->triangulate(i, &mesh, error)) {
            return false;
        }
        if (!mesh) {
            continue;
        }
        const std::size_t triangles = std::min(mesh->hasSt.size(), mesh->st.size() / 3);
        for (std::size_t t = 0; t < triangles; ++t) {
            if (!mesh->hasSt[t]) {
                continue;
            }
            SceneRaster::rasterizeTexels(&mesh->st[3 * t], tile, size, 0, 0, size, size, [&](int x, int y, const float* weights) {
                const PXR_NS::GfVec3f colour = geo->cornerBase(i, t, weights);
                float* texel = rgba->data() + ((std::size_t)y * size + x) * 4;
                texel[0] = colour[0];
                texel[1] = colour[1];
                texel[2] = colour[2];
                texel[3] = 1.f;
            });
        }
    }

    return true;
} // GeoTexturePaint::rasterizeCd

NATRON_NAMESPACE_EXIT
