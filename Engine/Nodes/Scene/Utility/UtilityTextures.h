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

#ifndef Engine_Nodes_Scene_Utility_UtilityTextures_h
#define Engine_Nodes_Scene_Utility_UtilityTextures_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <pxr/base/gf/vec4f.h>
#include <pxr/base/gf/vec4h.h>
#include <pxr/imaging/hio/types.h>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/UtilityMaterial.h"

NATRON_NAMESPACE_ENTER

struct UtilityTextureImage;

/**
 * @brief The levels of an image below its full-size one, built from it on first use and kept, stored as its
 * full-size level is. A copy holds the levels built so far.
 **/
class UtilityTextureMips {
public:
    UtilityTextureMips();
    UtilityTextureMips(const UtilityTextureMips& other);
    UtilityTextureMips& operator=(const UtilityTextureMips& other);
    ~UtilityTextureMips();

    // Null when stop ended the build, which the next call then starts again. MT-safe.
    const unsigned char* get(const UtilityTextureImage& image,
                             const std::atomic<bool>* stop,
                             int threads) const;

private:
    mutable std::mutex _mutex;
    mutable std::vector<PXR_NS::GfVec4f> _floats;
    mutable std::vector<PXR_NS::GfVec4h> _halves;
    mutable std::atomic<bool> _built { false };
};

/**
 * @brief One decoded image, linear RGBA, and its box-filtered mips. Each level halves the one before, never below
 * one texel, and its rows run from the bottom as texture coordinates do. The mips are built only when something
 * asks for them on the host: a device builds its own from the full-size level.
 *
 * The texels are half-float RGBA, unless some value of the image is past half's range, which keeps them float.
 * Every level of an image is stored the same way, each mip averaged in float from the level above and then stored.
 **/
struct UtilityTextureImage {
    int width = 0;
    int height = 0;
    // Every level, the full-size one included, whether mips() has built them yet or not.
    int levels = 0;
    // Whether the texels are float RGBA, in texels, rather than half-float RGBA, in halfTexels.
    bool storesFloat = false;
    // The full-size level of an image that stores float, empty otherwise.
    std::vector<PXR_NS::GfVec4f> texels;
    // The full-size level of an image that stores half, empty otherwise.
    std::vector<PXR_NS::GfVec4h> halfTexels;
    // The file's own wrap modes for s and t, which a useMetadata wrap reads; black when it has none.
    UtilityTextureRef::Wrap metadataWrap[2] = { UtilityTextureRef::eWrapBlack, UtilityTextureRef::eWrapBlack };
    // Some texel of the full-size level has an alpha below 1.
    bool translucent = false;
    // The least and greatest value of each channel over the full-size level as stored, NaN left out; zero for an
    // image whose texels nothing has scanned.
    float channelMin[4] = { 0.f, 0.f, 0.f, 0.f };
    float channelMax[4] = { 0.f, 0.f, 0.f, 0.f };
    // Never the same for two images UtilityTexturePool::loadImage() returned, so that a copy of the texels can
    // tell whether it holds this image's; 0 for an image made any other way, which no copy is taken to hold.
    std::uint64_t serial = 0;
    UtilityTextureMips mipCache;

    // The bytes of one texel: 16 for float, 8 for half.
    std::size_t texelBytes() const;
    // The texels of the full-size level.
    std::size_t texelCount() const;
    // The full-size level as stored, texelCount() texels of texelBytes() each.
    const unsigned char* fullLevel() const;
    // A texel of the full-size level as float.
    PXR_NS::GfVec4f texel(std::size_t index) const;

    // The levels below the full-size one, each after the one it halves, as many texels as utilityMipChainTexels()
    // counts past the full-size level and stored as it is, built on the first call on up to threads threads of the
    // global pool, 0 taking the calling task's budget. Null when stop ended the build. MT-safe.
    const unsigned char* mips(const std::atomic<bool>* stop = nullptr,
                              int threads = 0) const;
};

// Texel index of texels, stored float or half as storesFloat says, as float.
PXR_NS::GfVec4f utilityTexelAt(const unsigned char* texels,
                               bool storesFloat,
                               std::size_t index);

// Whether half-float holds v without overflowing to infinity; a NaN it holds as a NaN.
bool utilityHalfHolds(float v);

// The texels of every level of a width by height image, the full-size one included.
std::size_t utilityMipChainTexels(int width,
                                  int height);

// The levels of a width by height image, the full-size one included.
int utilityMipLevels(int width,
                     int height);

typedef std::shared_ptr<const UtilityTextureImage> UtilityTextureImageConstPtr;

// The footprint that reads the full-size level; Kernels/UtilityTypes.slang's kFinestLevel.
extern const float kUtilityFinestLevel;

/**
 * @brief A texture asset as loaded: one image, or for a <UDIM> path one per tile from 1001 to 1100,
 * null where the tile has no file.
 **/
struct UtilityTextureAsset {
    static constexpr int kUdimTileCount = 100;

    bool udim = false;
    std::vector<UtilityTextureImageConstPtr> tiles;

    bool loaded() const;
};

typedef std::shared_ptr<const UtilityTextureAsset> UtilityTextureAssetConstPtr;

/**
 * @brief Texture coordinates through ref's UsdTransform2d, as Kernels/Texture.slang's transformSt does.
 **/
PXR_NS::GfVec2f utilityTransformSt(const UtilityTextureRef& ref,
                                   const PXR_NS::GfVec2f& st);

// How much ref's UsdTransform2d widens a lookup, as a base 2 log like a footprint.
float utilityTransformFootprint(const UtilityTextureRef& ref);

/**
 * @brief One image's value at uv in [0, 1] across it, as Kernels/Texture.slang's sampleImage reads it: bilinear
 * within a level, linear between the two levels around the level of detail. footprint is the base 2 log of the
 * lookup's width in texture coordinates, kUtilityFinestLevel for the full-size level. A wrap of useMetadata takes the
 * image's own. Builds the image's mips on first use when the footprint reaches past the full-size level.
 **/
PXR_NS::GfVec4f utilitySampleImage(const UtilityTextureImage& image,
                                   const PXR_NS::GfVec2f& uv,
                                   float footprint,
                                   UtilityTextureRef::Wrap wrapS,
                                   UtilityTextureRef::Wrap wrapT);

// One level of an image, 0 the full-size one, bilinear; a level past the last reads the last. Black for an image
// without levels.
PXR_NS::GfVec4f utilitySampleImageLevel(const UtilityTextureImage& image,
                                        int level,
                                        const PXR_NS::GfVec2f& uv,
                                        UtilityTextureRef::Wrap wrapS,
                                        UtilityTextureRef::Wrap wrapT);

struct UtilityTextureAsset;

/**
 * @brief A UsdUVTexture's output as Kernels/Texture.slang's sampleBinding gives it, at uv already through its
 * UsdTransform2d (see utilityTransformSt): ref's scale, bias and channel selection over the texel, or over its
 * fallback where there is none. asset is the one acquire() returned for ref, null for none. A UDIM asset finds its
 * tile from the integer part of uv, each tile covering one unit square.
 **/
PXR_NS::GfVec4f utilitySampleTexture(const UtilityTextureRef& ref,
                                     const UtilityTextureAsset* asset,
                                     const PXR_NS::GfVec2f& uv,
                                     float footprint);

/**
 * @brief A bound on each channel of the output utilitySampleTexture() gives for ref over any uv and footprint: the
 * largest |scale * v + bias| of the values v a lookup can return, which are those of every tile of asset, black where
 * a wrap is black, and the fallback where a tile can be missing.
 **/
PXR_NS::GfVec4f utilityTextureOutputBound(const UtilityTextureRef& ref,
                                          const UtilityTextureAsset* asset);

/**
 * @brief Every texture the scene's materials read, each loaded once through HioImage, so files,
 * UDIM tiles and natron:// live textures share one path. A live texture's URI carries its content
 * version, so a new version is a new asset. Failed loads are kept as failures rather than retried
 * every frame. MT-safe.
 **/
class UtilityTexturePool {
public:
    typedef std::pair<std::string, int> Key;

    UtilityTexturePool();
    ~UtilityTexturePool();

    // Null when the asset could not be read, which failures() then names, or when stop ended the load,
    // which leaves the asset unloaded for the next acquire() to load. A load splits its work over up to threads
    // threads of the global pool; 0 takes the calling task's thread budget.
    UtilityTextureAssetConstPtr acquire(const std::string& asset,
                                        UtilityTextureRef::ColorSpace colorSpace,
                                        const std::atomic<bool>* stop = nullptr,
                                        int threads = 0);
    // Loads every asset of keys not yet held, several at once on up to threads threads of the global pool, as
    // acquire() would load each, so that the acquire() of each that follows finds it held. Returns false when stop
    // ended it.
    bool prefetch(const std::set<Key>& keys,
                  const std::atomic<bool>* stop = nullptr,
                  int threads = 0);
    // Drops every asset not in keys, failures included.
    void retainOnly(const std::set<Key>& keys);
    // One line per asset that could not be read, naming it.
    std::vector<std::string> failures() const;
    std::size_t size() const;

    // Decodes one file, or returns null and says why in error; null with error empty when stop ended it.
    static UtilityTextureImageConstPtr loadImage(const std::string& path,
                                                 UtilityTextureRef::ColorSpace colorSpace,
                                                 std::string* error,
                                                 const std::atomic<bool>* stop = nullptr,
                                                 int threads = 0);

private:
    struct Entry {
        UtilityTextureAssetConstPtr asset;
        std::string error;
    };

    mutable std::mutex _mutex;
    std::map<Key, Entry> _entries;
};

typedef std::shared_ptr<UtilityTexturePool> UtilityTexturePoolPtr;

/**
 * @brief Converts pixelCount pixels of components channels of type, packed as HioImage reads them, to the linear RGBA
 * texels of image's full-size level as UtilityTexturePool::loadImage() does, on up to threads threads of the global
 * pool, 0 taking the calling task's budget. decode takes colour channels through the sRGB transfer, never alpha. The
 * texels are stored half unless a value is past half's range, which stores them float. Sets image's storesFloat,
 * texels, halfTexels, channelMin, channelMax and translucent, whether a texel's alpha is below 1, and returns false,
 * leaving them partly written, when stop ended it.
 **/
bool utilityConvertTexels(const unsigned char* pixels,
                          std::size_t pixelCount,
                          PXR_NS::HioType type,
                          int components,
                          bool decode,
                          UtilityTextureImage* image,
                          const std::atomic<bool>* stop = nullptr,
                          int threads = 0);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityTextures_h
