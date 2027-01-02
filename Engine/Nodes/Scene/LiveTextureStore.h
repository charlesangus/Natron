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

#ifndef Engine_Nodes_Scene_LiveTextureStore_h
#define Engine_Nodes_Scene_LiveTextureStore_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/GlobalDefines.h"
#include "Global/Macros.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"

// Free of USD: the store is filled by Natron renders, which know nothing of pxr.

// The URI scheme live textures are served under: natron://<node>/<layer>?v=<hash>, and for a UDIM
// set natron://<node>/<layer>.<UDIM>?v=<hash>, whose tiles are natron://<node>/<layer>.1001?v=<hash>
// and so on. USD and Storm find a set's tiles by putting each tile number from 1001 to 1100 in
// place of the token and resolving the result, so the query after it reaches every tile URI.
#define kLiveTextureScheme "natron"
#define kLiveTextureUdimToken "<UDIM>"

NATRON_NAMESPACE_ENTER

namespace SceneLensMapBake {
struct Request;
}

// What a live texture that exists but cannot be served shows in every renderer, bright so that it is
// seen: linear RGBA.
constexpr float kLiveTextureMissingColour[4] = { 1.f, 0.f, 1.f, 1.f };

/**
 * @brief One rendered live texture, immutable once stored but for LiveTextureStore::rewriteFrozen():
 * width x height RGBA float pixels, rows bottom-up as Natron renders them, after a small header, as LiveTextureFile.h lays them out. The colour is not premultiplied, as USD
 * textures are not: where an RGBA image's alpha is 0, within kTransparentFillBand texels of one
 * with an alpha, the colour is that of the nearest texels with an alpha, so filtering across its
 * edges blends in no black; farther out it is as rendered. A source delivered premultiplied
 * (LiveTextureSource::premultiplied) keeps the colour as rendered, which filters without the fill. The header and the pixels are one
 * buffer, which is what the natron:// asset serves without a copy.
 **/
class LiveTextureBuffer {
public:
    /*
     * Bilinear filtering at mip level k reaches 2^(k+1) - 1 texels past the last one with an alpha,
     * so 8 keeps levels 0 to 2, up to 4x minification, free of black. Beyond that an edge is under
     * a pixel on screen, and a wider band would smear colour across uncovered areas that show when
     * the alpha is not used.
     */
    static constexpr int kTransparentFillBand = 8;

    // Null when the size is not positive or does not fit in memory.
    static std::shared_ptr<LiveTextureBuffer> create(int width, int height);

    int getWidth() const
    {
        return _width;
    }

    int getHeight() const
    {
        return _height;
    }

    // Row y, 0 being the bottom one, of 4 * width floats.
    float* getRow(int y);
    const float* getRow(int y) const;

    // The header and pixels, as the asset serves them.
    const std::shared_ptr<const char>& getBytes() const
    {
        return _bytes;
    }

    std::size_t getByteSize() const
    {
        return _byteSize;
    }

    // The file render delegates read this from, with its mip chain; empty while in plain memory.
    const std::string& getFilePath() const
    {
        return _filePath;
    }

    /**
     * @brief Wraps bytes mapped from filePath, read-only, whose owner removes the file when the last
     * reference to them goes. The chain's lower levels follow the pixels in the same bytes.
     **/
    static std::shared_ptr<const LiveTextureBuffer> fromFile(const std::shared_ptr<const char>& bytes,
                                                             std::size_t byteSize,
                                                             int width,
                                                             int height,
                                                             const std::string& filePath);

    /**
     * @brief Reads back what getBytes() holds: false, leaving the outputs untouched, for bytes
     * that are not a live texture or are truncated.
     **/
    static bool parse(const char* bytes,
                      std::size_t size,
                      int* width,
                      int* height,
                      const float** pixels);

private:
    LiveTextureBuffer() = default;

    std::shared_ptr<const char> _bytes;
    std::size_t _byteSize = 0;
    float* _pixels = nullptr;
    int _width = 0;
    int _height = 0;
    std::string _filePath;
};

typedef std::shared_ptr<const LiveTextureBuffer> LiveTextureBufferConstPtr;

/**
 * @brief Where a live texture lies, in the full-scale pixel coordinates of its source's image: the
 * texture holds window, and texture coordinates 0 to 1 span format, so the overscan around the
 * format is read at coordinates outside 0 to 1. Null when not known.
 **/
struct LiveTextureWindow {
    RectI format;
    RectI window;
    double pixelAspectRatio = 1.;

    bool isNull() const
    {
        return format.isNull() || window.isNull();
    }

    /**
     * @brief The scale and translation that take a texture coordinate over format to one over
     * window: (1, 1) and (0, 0) when null.
     **/
    void getUvTransform(double scale[2],
                        double translation[2]) const;
};

// One undistort map of a lens-map live texture, and the frame from which it is authored.
struct LiveTextureLensMap {
    double frame = 0.;
    std::shared_ptr<const SceneLensMapBake::Request> request;
};

/**
 * @brief An image input a scene layer authors as a natron:// texture: which node's image, at
 * which frames, under which URI. Recorded in the layer's payload entry, so consumers find what
 * they must render before Hydra reads the stage, without traversing it.
 *
 * A lens-map source is baked from a lens model (SceneLensMapBake) instead of rendered from a node:
 * it has no node, and lensMaps holds its maps.
 **/
struct LiveTextureSource {
    enum KindEnum {
        eKindImage = 0,
        eKindLensMap
    };

    KindEnum kind = eKindImage;
    NodeWPtr node;
    // The node whose layer authors the texture, which warns when it cannot be rendered.
    NodeWPtr consumer;
    // The consumer's input the image is connected to, -1 when not known.
    int inputNb = -1;
    // The consumer's fully qualified script name, as SceneNodeAuthoring::markLiveTexture authors it.
    std::string consumerName;
    // The source's fully qualified script name and the layer read, as the URI names them.
    std::string nodeName;
    std::string layer;
    U64 contentHash = 0;
    // Serves the colour as rendered, premultiplied by alpha, for a shader that composites it over
    // another value itself and would otherwise have to premultiply it again.
    bool premultiplied = false;
    // Whether the image changes over time; a static one has one URI at every frame.
    bool varying = false;
    // The frames the layer authors samples at, as SceneNodeAuthoring::getSampleFrames does.
    double firstFrame = 0.;
    double lastFrame = 0.;
    // Filled by SceneNodeAuthoring::recordLiveTexture: one window per frame from firstFrame when
    // varying, else one. A texture is rendered over the window its layer authored coordinates for.
    // Shared, as the copies of a source made for each of its frames read the same windows.
    std::shared_ptr<const std::vector<LiveTextureWindow>> windows;
    // A lens map's maps by ascending frame. At a frame the map is the last one at or before it,
    // the first before them all, as USD holds an asset path's samples.
    std::vector<LiveTextureLensMap> lensMaps;
    // The UDIM tiles the source declares (kNatronMetadataKeyUdimTiles), sorted and without
    // duplicates; empty for a single texture. With frameTiles, every tile any frame declares. Each
    // tile is rendered over the format the source has under that tile, without the overscan, and
    // windows are not read.
    std::vector<int> tiles;
    // Filled by SceneNodeAuthoring::getLiveTextureSource for a varying UDIM source: the tiles
    // declared at each frame from firstFrame, as windows are, empty where a frame declares none or
    // does not parse. Otherwise null, and tiles holds the set at every frame. Shared as windows are.
    std::shared_ptr<const std::vector<std::vector<int>>> frameTiles;
    // For a varying UDIM source, the warning naming the frames that declare no tiles, or whose
    // declaration does not parse, where the set shows nothing; empty when every frame has tiles.
    std::string missingTilesWarning;
    // For a varying source whose frames differ only by what each draws, a version per frame from
    // firstFrame, indexed as windows are, equal wherever two frames show the same image: those
    // frames share a URI, so stepping between them renders and reloads nothing. Null otherwise,
    // and the version folds in contentHash and the frame.
    std::shared_ptr<const std::vector<U64>> frameVersions;
    // The last tile USD and Storm look for: tiles above it are rendered but never read.
    static constexpr int kLastUsdUdimTile = 1100;

    // The lens map at frame, null for an image or a lens map without maps.
    const SceneLensMapBake::Request* getLensMap(double frame) const;

    // The frame whose image the texture shows at frame: USD holds the sample at or before it.
    double getSourceFrame(double frame) const;

    bool isUdim() const
    {
        return !tiles.empty();
    }

    // The texture's URI at frame; a UDIM set's holds kLiveTextureUdimToken where its tiles' differ.
    std::string getUri(double frame) const;

    // The URI of tile of a UDIM set at frame: getUri(frame) with the tile number for the token.
    std::string getTileUri(double frame,
                           int tile) const;

    // The tiles of a UDIM set at frame: those frameTiles holds for it, else tiles.
    const std::vector<int>& getTiles(double frame) const;

    // The tiles at frame above kLastUsdUdimTile, which nothing reading the set through USD sees.
    std::vector<int> getTilesBeyondUsd(double frame) const;

    // The warning naming getTilesBeyondUsd() for the set at frame, empty when there are none.
    std::string getTilesBeyondUsdWarning(double frame) const;

    // The window recorded for frame, null when none was.
    LiveTextureWindow getWindow(double frame) const;

    // What a texture of the source at frame is stored as rendered from (LiveTextureOrigin::contentHash).
    U64 getOriginHash(double frame) const;

    static std::string makeUri(const std::string& nodeName,
                               const std::string& layer,
                               U64 version,
                               bool premultiplied = false);

private:
    U64 getVersion(double frame) const;

    // The index of frame in windows and frameTiles: 0 for a source that does not vary.
    double getRecordedIndex(double frame) const;
};

typedef std::vector<LiveTextureSource> LiveTextureSourceList;

/**
 * @brief What a stored texture was rendered from, which LiveTextureStore::rewriteFrozen() matches
 * a painted rectangle against. node is compared, never dereferenced.
 **/
struct LiveTextureOrigin {
    const Node* node = nullptr;
    U64 contentHash = 0;
    std::string layer;
    bool premultiplied = false;
    // The frame of the source's image the texture shows, which only a varying source's depends on.
    bool varying = false;
    double frame = 0.;
    // 0 for a single texture.
    int tile = 0;
    // The pixels of the source's image the texture holds, as LiveTextureWindow::window.
    RectI window;
    // For a UDIM tile, the set's URI and tiles.
    std::string setUri;
    std::vector<int> setTiles;
};

/**
 * @brief A stored texture of a frozen node that a stroke's paint is written into, as a renderer
 * holding the texture finds it.
 **/
struct LiveTextureTarget {
    // The URI a material names: a single texture's, or a UDIM set's holding kLiveTextureUdimToken.
    std::string uri;
    // For a UDIM set, the tile's index among the set's tiles up to kLastUsdUdimTile, which is
    // where Storm puts it in its texture array; -1 for a single texture.
    int layer = -1;
    int width = 0;
    int height = 0;
    // The tile of the source's image it shows, and the layer and pixels of it, as
    // LiveTextureOrigin has them.
    int tile = 0;
    std::string sourceLayer;
    RectI window;
    bool premultiplied = false;
};

/**
 * @brief The rendered live textures by URI, which the natron:// resolver serves. Filled only by
 * renders (prepare()), never by the resolver, and held to PaintMemory's budget, which drops the
 * least recently used of them and the paint pages together, except the textures of a prepare()
 * under way and of the last one finished, which stay even over budget. Cleared on cache purge and Free GPU Memory: a texture Storm needs again is
 * rendered again by the consumer that needs it. A texture is always of the project's first view:
 * neither its URI nor the layers authoring it are per view. One buffer may be stored under several
 * URIs, the same UDIM tile under successive versions of its set, and counts against the budget
 * once. MT-safe.
 **/
class LiveTextureStore {
public:
    static LiveTextureStore& instance();

    void insert(const std::string& uri,
                const LiveTextureBufferConstPtr& buffer);

    // Null when uri is not stored. Marks it used.
    LiveTextureBufferConstPtr find(const std::string& uri);

    bool contains(const std::string& uri) const;

    void clear();

    // A budget of the store's own, besides PaintMemory's; 0, the default, for none.
    void setByteBudget(std::size_t bytes);
    std::size_t getByteBudget() const;
    std::size_t getByteSize() const;

    // How many textures prepare() renders at once; 0, the default, for the hardware concurrency.
    void setMaxConcurrentRenders(std::size_t renders);
    std::size_t getMaxConcurrentRenders() const;
    // The most textures one prepare() call has rendered at once since the limit was last set.
    std::size_t getPeakConcurrentRenders() const;

    struct Stats {
        // Calls to prepare() since the process began.
        std::size_t prepareCount = 0;
        // Bytes of every distinct buffer held, patched and frozen ones included.
        std::size_t bytes = 0;
        // Stored URIs, and the most that differ only in their version query.
        std::size_t versions = 0;
        std::size_t maxVersionsPerKey = 0;
        // Since the process began: rewrites of a held node's textures, those that found no stored
        // texture of it to write, and the textures they wrote.
        std::size_t heldRewrites = 0;
        std::size_t heldRewritesUntargeted = 0;
        std::size_t heldTexturesWritten = 0;
        // Since the process began: the prepare() calls that waited for a pin, the nanoseconds they
        // waited in all, and those an abort ended first. Then the last such wait, and the nodes pinned now.
        std::size_t pinWaits = 0;
        std::uint64_t pinWaitNs = 0;
        std::size_t pinWaitAborts = 0;
        std::uint64_t lastPinWaitNs = 0;
        std::size_t pinnedNodes = 0;
        // Textures, each tile counted, that prepare() rendered in full since the process began.
        std::size_t rendered = 0;
    };

    Stats getStats() const;

    /**
     * @brief Renders the texture of every source in sources at frame that the store lacks, and
     * waits for them: all at once, each on a thread of its own, so a caller in the middle of a render
     * (USDRender) keeps its render state. Renders nothing on the main thread, which must never wait on a render.
     * A texture that cannot be rendered, there or elsewhere, stays missing, which every renderer
     * shows as kLiveTextureMissingColour, and its consumer gets a warning.
     *
     * A UDIM source has a texture per tile, each rendered under that tile's render context
     * (RenderContextName::udimTile()). A tile whose udimTileVersion() at the source frame is held
     * under an earlier URI of its set is stored under the new one too, without rendering: an edit
     * that changes some tiles renders only those. A tile that cannot be rendered is stored as
     * kLiveTextureMissingColour, so the set still finds it and shows what is missing, and is tried
     * again on the next call; its consumer gets a warning naming the tile. A stand-in whose tile's
     * format is not known takes another tile's format, else the source's outside any tile. Tiles
     * above LiveTextureSource::kLastUsdUdimTile are rendered and warned about, and so are the frames
     * a set's missingTilesWarning names. A texture that fails is tried once per call, however many
     * sources name it.
     *
     * Once aborted, called on the calling thread only, returns true, the textures being rendered are
     * stopped and prepare() returns without the rest: what it did not finish is not a failure and
     * warns no one, and a later prepare() renders it.
     *
     * Returns how many textures, counting each tile, it could not render.
     **/
    int prepare(const LiveTextureSourceList& sources,
                double frame,
                const std::function<bool()>& aborted = std::function<bool()>());

    /**
     * @brief prepare() of images and lensMaps together, held as one for the frame on screen, but
     * for the maps still to bake, which may take a map file's whole load: those stop on
     * lensMapsAborted, and the images only on aborted.
     **/
    void prepareWithLensMaps(const LiveTextureSourceList& images,
                             const LiveTextureSourceList& lensMaps,
                             double frame,
                             const std::function<bool()>& aborted,
                             const std::function<bool()>& lensMapsAborted);

    /**
     * @brief The texture uri as a file a render delegate can read, with its mip chain, written the
     * first time a delegate asks so a session that only uses Storm never touches shared memory. From
     * then on the store holds the file's mapping in place of its own copy. Holding the result keeps
     * the file past eviction and clear(), which is what lets a renderer close and reopen it
     * mid-render. Blocks only callers asking for the same uri while the file is written. Null when
     * there is no such file, with the reason in getFailure() and the consumers warned; a texture that
     * did not fit is not tried again until it is rendered again.
     *
     * A file that does not fit because shared memory is full is a failure of its own, getNoRoom(),
     * not a missing texture: the files already held stay, so a render under way keeps the image it
     * reads, and the caller fails its render. prepare() and insert() of the uri clear it, which is
     * what lets a later render try again.
     **/
    LiveTextureBufferConstPtr exportToSharedMemory(const std::string& uri);

    /**
     * @brief While one lives, exportToSharedMemory() on this thread gives up once aborted returns
     * true, whether it is waiting for another caller's export or writing the file: it returns null,
     * leaving no file and recording no failure. Delegates filter their materials on the thread that
     * renders, so a render sets one up for as long as it can be cancelled. aborted is called from
     * TBB's threads too.
     **/
    class ExportAbortScope {
    public:
        explicit ExportAbortScope(const std::function<bool()>& aborted);
        ~ExportAbortScope();

        ExportAbortScope(const ExportAbortScope&) = delete;
        ExportAbortScope& operator=(const ExportAbortScope&) = delete;

    private:
        std::function<bool()> _outer;
    };

    // The abort check the innermost ExportAbortScope of this thread set, empty outside any.
    static std::function<bool()> currentExportAbort();

    // The name of the node whose image a file from exportToSharedMemory() holds, empty for any other.
    std::string getSourceOfFile(const std::string& path) const;

    // Why uri's image could not be exported for lack of room in shared memory, naming the texture
    // and the space needed and free; empty if it could.
    std::string getNoRoom(const std::string& uri) const;

    // The same for any texture the latest prepare() calls asked for.
    std::string getAnyNoRoom() const;

    /**
     * @brief The reason uri could not be rendered or exported, empty if it was not tried or
     * succeeded. For the URI of a UDIM set, its tiles' reasons.
     **/
    std::string getFailure(const std::string& uri) const;

    /**
     * @brief The tile numbers of the UDIM set uri that could not be rendered, in ascending tile order;
     * empty if none failed.
     **/
    std::vector<int> getFailedTiles(const std::string& uri) const;

    /**
     * @brief Held by a consumer from reading its live textures' failures to setting or clearing
     * its message from them. prepare() and exportToSharedMemory() record a failure before they warn
     * of it and warn under this lock, so a consumer that read no failure cannot clear a warning
     * posted after its read, and one that reads after the warning finds its failure. Recursive, as
     * a message change on the main thread may evaluate a consumer there.
     **/
    std::unique_lock<std::recursive_mutex> lockWarnings() const;

    /**
     * @brief How many times prepare() has rendered each tile, by tile number; 0 stands for a
     * texture that is not a UDIM tile. Tiles reused from an earlier URI or already stored count
     * nothing.
     **/
    std::map<int, std::size_t> getRenderCounts() const;

    // insert(), recording what the texture was rendered from, as prepare() does.
    void insert(const std::string& uri,
                const LiveTextureBufferConstPtr& buffer,
                const LiveTextureOrigin& origin);

    /**
     * @brief While a stroke is painted, the textures of node keep the address they had when it
     * began, contentHash, so that no renderer reloads a whole texture for each dab: the dabs reach
     * the renderers holding the textures as they are painted, and rewriteFrozen() writes them into
     * the stored textures. varying is whether the node varied over frames
     * then: a stroke's own items may make it vary, which would move the address too. A node
     * already frozen keeps what it was first frozen with.
     **/
    void freeze(const Node* node,
                U64 contentHash,
                bool varying = false);

    /**
     * @brief As freeze() for a source with frameVersions, whose textures are stored by their frame's
     * version: only the textures of version contentHash are painted, and only by a paint at frame,
     * floored, the one frame the stroke's paint is known to show.
     **/
    void freezeAtFrame(const Node* node,
                       U64 contentHash,
                       double frame);

    // False when node is not frozen.
    bool getFrozen(const Node* node,
                   U64* contentHash,
                   bool* varying = nullptr) const WARN_UNUSED_RETURN;

    // What names node's current freeze among all freezes, which its pin keeps; 0 when not frozen.
    U64 getFrozenGeneration(const Node* node) const WARN_UNUSED_RETURN;

    /**
     * @brief Ends freeze(). The patched textures stay under their URIs, for renderers still
     * reading them. They show what the strokes painted, so the node either keeps its frozen
     * address for what it now renders, which they then match, or moves to one that differs from
     * every address it had while frozen. Returns whether every patch since freeze() was written
     * in full: false when one was skipped or failed, leaving a stored texture of the frozen
     * address unlike the node's render.
     **/
    bool thaw(const Node* node);

    /**
     * @brief As thaw(), but the textures of the frozen hash stay held for rewriteHeld() and
     * out of eviction until unpin(), and prepare() waits for unpin() before it serves them, as
     * they lag the node's render until then. Each freeze is pinned apart, under the generation
     * getFrozenGeneration() gave it, which *generation receives, so that the pins of strokes
     * overlapping in time hold and complete their own textures.
     **/
    bool thawPinned(const Node* node,
                    U64* generation = nullptr);
    // Drops the pin of generation. Returns whether every rewrite of the pin was written in full;
    // true when there is no such pin.
    bool unpin(const Node* node,
               U64 generation);
    // Whether node holds any pin.
    bool isPinned(const Node* node) const;

    /**
     * @brief The stored textures of node's frozen hash showing tile at frame, with untiled its
     * single textures too, that rewriteFrozen() would write; those in shared memory are left out.
     **/
    std::vector<LiveTextureTarget> getFrozenTargets(const Node* node,
                                                    double frame,
                                                    int tile,
                                                    bool untiled);

    /**
     * @brief Turns rgba, width * height texels premultiplied as Natron renders them, into what a
     * texture that is not premultiplied holds: the alpha divided out, and the colour of
     * transparent texels filled from the covered ones within kTransparentFillBand.
     **/
    static void unpremultiplyAndFill(int width,
                                     int height,
                                     std::vector<float>* rgba);

    /**
     * @brief Called with rect, in the pixels of the source's image (of tile for a UDIM tile), and
     * a layer as LiveTextureSource::layer names it: fills rgba with rect's RGBA texels,
     * premultiplied as Natron renders them, rows bottom-up. False when it cannot.
     **/
    typedef std::function<bool(int tile, const std::string& layer, const RectI& rect, std::vector<float>* rgba)> TexelRender;

    // Called with the texels rewriteFrozen() wrote into target: rect in the pixels of the source's
    // image, and its texels as the texture holds them, RGBA rows bottom-up.
    typedef std::function<void(const LiveTextureTarget& target, const RectI& rect, const std::vector<float>& rgba)> Rewritten;

    /**
     * @brief Rewrites, in every stored texture of node's frozen hash showing tile at frame, and
     * with untiled in its single textures too, the texels rect changed: the rectangle itself and the kTransparentFillBand texels
     * around it whose fill reads it, from render's texels over a band twice as wide. Textures in
     * shared memory are left alone. Calls rewritten, when set, for each texture written, and
     * returns how many were.
     **/
    std::size_t rewriteFrozen(const Node* node,
                              double frame,
                              int tile,
                              bool untiled,
                              const RectI& rect,
                              const TexelRender& render,
                              const Rewritten& rewritten = Rewritten());
    // As rewriteFrozen(), for the freeze of generation while it is frozen and while it is pinned
    // after; nothing once it is neither.
    std::size_t rewriteHeld(const Node* node,
                            U64 generation,
                            double frame,
                            int tile,
                            bool untiled,
                            const RectI& rect,
                            const TexelRender& render,
                            const Rewritten& rewritten = Rewritten());

private:
    LiveTextureStore();
    ~LiveTextureStore();

    struct Entry {
        LiveTextureBufferConstPtr buffer;
        std::list<std::string>::iterator use;
        // PaintMemory::now() when last used.
        std::uint64_t used = 0;
        // Stands in for a texture that could not be rendered.
        bool fallback = false;
        // Whom to warn if a delegate's export fails, long after prepare() returned.
        std::vector<NodeWPtr> consumers;
        LiveTextureOrigin origin;
    };

    void evictLocked();
    // Marks entry the most recently used.
    void touchLocked(std::map<std::string, Entry>::iterator entry);
    // The least recently used entry evictLocked() may drop, or end().
    std::list<std::string>::iterator coldestLocked();
    // Whether entry is one rewriteFrozen() paints in place for a frozen node.
    bool isFrozenTargetLocked(const Entry& entry) const;
    void insertLocked(const std::string& uri,
                      const LiveTextureBufferConstPtr& buffer,
                      bool fallback,
                      const LiveTextureOrigin& origin = LiveTextureOrigin());
    void eraseLocked(std::map<std::string, Entry>::iterator entry);
    void setFailureLocked(const std::string& uri,
                          const std::string& failure,
                          const std::vector<int>& tiles = std::vector<int>());
    // Records failure as tile's in the UDIM set setUri, or clears it when empty, and makes the set's
    // failure and failed tiles from what its tiles record: tiles render, fail and export apart.
    void setTileFailureLocked(const std::string& setUri,
                              int tile,
                              const std::string& failure);
    // Points entry at buffer, which holds the same image, keeping the counts of shared buffers.
    void replaceBufferLocked(std::map<std::string, Entry>::iterator entry,
                             const LiveTextureBufferConstPtr& buffer);
    void addConsumerLocked(const std::string& uri,
                           const NodeWPtr& consumer);
    std::vector<LiveTextureBufferConstPtr> releaseUnusedFilesLocked(const std::string& keptUri,
                                                                    std::size_t bytes);

    mutable std::mutex _mutex;
    std::condition_variable _rendered;
    std::map<std::string, Entry> _entries;
    // Most recently used first.
    std::list<std::string> _uses;
    std::set<std::string> _rendering;
    std::set<std::string> _exporting;
    // Files alive through a delegate's reference after their entry left the store: a texture
    // rendered again must not write a second file under the same URI.
    std::map<std::string, std::weak_ptr<const LiveTextureBuffer>> _exported;
    std::map<std::string, std::string> _failures;
    std::map<std::string, std::vector<int>> _failedTiles;
    // The failure of each failed tile of each UDIM set, by set URI and tile.
    std::map<std::string, std::map<int, std::string>> _setTileFailures;
    std::map<int, std::size_t> _renderCounts;
    std::map<std::string, std::string> _noRoom;
    // The URIs of the prepare() calls under way, with how many hold each.
    std::map<std::string, int> _pinned;
    std::set<std::string> _lastPrepared;
    // How many URIs hold each buffer, which counts in _byteSize once.
    std::map<const LiveTextureBuffer*, int> _bufferUses;
    // The rendered UDIM tiles by what they show (source, layer, tile, frame and tile version), for
    // as long as a URI holds them.
    std::map<U64, std::weak_ptr<const LiveTextureBuffer>> _tiles;
    std::size_t _byteSize = 0;
    std::atomic<std::size_t> _prepareCount { 0 };
    std::atomic<std::size_t> _renderedTiles { 0 };
    std::atomic<std::size_t> _heldRewrites { 0 };
    std::atomic<std::size_t> _heldRewritesUntargeted { 0 };
    std::atomic<std::size_t> _heldTexturesWritten { 0 };
    std::atomic<std::size_t> _pinWaits { 0 };
    std::atomic<std::uint64_t> _pinWaitNs { 0 };
    std::atomic<std::size_t> _pinWaitAborts { 0 };
    std::atomic<std::uint64_t> _lastPinWaitNs { 0 };
    std::size_t _byteBudget;
    std::atomic<std::size_t> _maxConcurrentRenders { 0 };
    std::atomic<std::size_t> _peakConcurrentRenders { 0 };
    struct Frozen {
        U64 generation = 0;
        U64 contentHash = 0;
        bool varying = false;
        // Set by freezeAtFrame(): the floored frame whose paint alone may be written.
        bool atFrame = false;
        double frame = 0.;
        // What rewriteFrozen() rewrote, owned by this URI alone.
        std::set<LiveTextureBufferConstPtr> patched;
        // A texture the patched rectangle reaches was left as it was.
        bool incomplete = false;
        // Every URI found to paint: one gone since holds none of the later dabs,
        // while a renderer may still show it.
        std::set<std::string> targets;
    };
    std::map<const Node*, Frozen> _frozen;
    // What thawPinned() kept of _frozen, by node and generation.
    std::map<std::pair<const Node*, U64>, Frozen> _pins;
    U64 _lastGeneration = 0;
    // Signalled under _mutex when a pin goes.
    std::condition_variable _unpinned;
    /*
     * The rewrites of each node's held textures of a content hash while prepare() renders a texture
     * of it: a render that a rewrite overlapped may lack the rewrite's paint, the rewrite having
     * found no entry to write before the render stored its own.
     */
    struct RewriteWatch {
        U64 rewrites = 0;
        int renders = 0;
    };
    std::map<std::pair<const Node*, U64>, RewriteWatch> _rewriteWatches;
    // The freeze of node of generation, frozen or pinned; with generation 0 the current freeze.
    Frozen* heldLocked(const Node* node,
                       U64 generation);
    // Whether node holds a pin of contentHash.
    bool isPinnedLocked(const Node* node,
                        U64 contentHash) const;
    std::size_t rewriteLocked(U64 generation,
                              const Node* node,
                              double frame,
                              int tile,
                              bool untiled,
                              const RectI& rect,
                              const TexelRender& render,
                              const Rewritten& rewritten);
    // Held while rewriteFrozen() writes.
    mutable std::mutex _rewriteMutex;
    // See lockWarnings(); taken before _mutex, never while holding it.
    mutable std::recursive_mutex _warningMutex;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_LiveTextureStore_h
