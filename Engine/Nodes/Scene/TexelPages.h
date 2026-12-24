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

#ifndef Engine_Nodes_Scene_TexelPages_h
#define Engine_Nodes_Scene_TexelPages_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The texels paint is laid into directly, held as pages of kPageSize x kPageSize
 * half-float texels: premultiplied RGBA plus how much paint each texel has taken, 0 to 1.
 *
 * A page exists only once it is read or written. A page read before it is written holds the base,
 * which the BaseFill gives; a written page is painted. Past the memory budget the pages used
 * least recently leave memory: a base page is dropped and filled again when read, a painted page
 * is spilled to an unlinked file and read back from it, so no amount of paint is ever refused.
 *
 * Texels are addressed as SceneRaster lays a UDIM tile out: texel (x, y) of a size x size tile
 * has its centre at u = tileU + (x + 0.5) / size, v = tileV + (y + 0.5) / size, rows bottom-up.
 * Pages are copied in and out whole, so any number of threads may read and write at once.
 **/
class TexelPages {
public:
    static constexpr int kPageSize = 64;
    static constexpr int kPageTexels = kPageSize * kPageSize;
    static constexpr std::size_t kPageBytes = (std::size_t)kPageTexels * 5 * sizeof(PXR_NS::GfHalf);
    // How far paint grows past the edge of a UV island into the texels no face covers, so that
    // filtering across the edge reads the paint rather than what lies outside the island.
    static constexpr int kSeamGutter = 2;

    struct PageKey {
        std::int32_t tile = 1001;
        // A plane of the painted texture, numbered as its owner numbers them.
        std::int32_t plane = 0;
        // The page's column and row within its tile.
        std::int32_t px = 0;
        std::int32_t py = 0;

        bool operator==(const PageKey& other) const
        {
            return (tile == other.tile) && (plane == other.plane) && (px == other.px) && (py == other.py);
        }

        bool operator!=(const PageKey& other) const
        {
            return !(*this == other);
        }

        bool operator<(const PageKey& other) const
        {
            if (tile != other.tile) {
                return tile < other.tile;
            }
            if (plane != other.plane) {
                return plane < other.plane;
            }
            if (py != other.py) {
                return py < other.py;
            }

            return px < other.px;
        }
    };

    // A page's texels as floats, element x + y * kPageSize; texels past the tile's edge are unused.
    struct PageData {
        std::vector<float> rgba = std::vector<float>((std::size_t)kPageTexels * 4, 0.f);
        std::vector<float> touched = std::vector<float>((std::size_t)kPageTexels, 0.f);
    };

    /**
     * @brief Writes the base of texels, a rectangle within one tile, into rgba: premultiplied RGBA,
     * row-major and bottom-up with a stride of texels.width(). False with *error set when the base
     * cannot be read.
     **/
    typedef std::function<bool(int tile, int plane, const RectI& texels, float* rgba, std::string* error)> BaseFill;

    // A page as halves: the rgba of each texel, then the touched value of each texel.
    static constexpr std::size_t kPageHalves = (std::size_t)kPageTexels * 5;

    static void pack(const PageData& page, std::vector<PXR_NS::GfHalf>* halves);
    static void unpack(const PXR_NS::GfHalf* halves, PageData* page);

    /**
     * @brief A painted page, never changed once made, so the working pages, published snapshots
     * and undo journals all hold the same one. It lives in memory or in a spill file as the
     * memory budget decides.
     **/
    struct Page;
    typedef std::shared_ptr<const Page> PagePtr;

    // A page's texels. A spilled page is read from its file and stays spilled.
    static bool readPage(const PagePtr& page, PageData* data, std::string* error) WARN_UNUSED_RETURN;

    // The painted pages of one row of pages of a tile's plane, and those rows keyed by their
    // first page (px 0).
    typedef std::map<PageKey, PagePtr> PageRow;
    typedef std::map<PageKey, std::shared_ptr<const PageRow>> PaintedRows;
    typedef std::shared_ptr<const PaintedRows> Painted;

    // A page as it was, to put it back: a null page was not painted and goes back to the base.
    struct Snapshot {
        PageKey key;
        PagePtr page;
    };

    /**
     * @brief Resident pages held to a byte limit across every TexelPages using it. Past the limit,
     * the pages used least recently are spilled, or dropped when they only cache the base.
     **/
    class Budget;
    typedef std::shared_ptr<Budget> BudgetPtr;

    // The process' budget, which PaintMemory holds together with the live textures.
    static BudgetPtr sharedBudget();

    // Bytes of the pages resident under sharedBudget().
    static std::size_t sharedResidentBytes();

    // PaintMemory::limitBytes(), which the pages under sharedBudget() share.
    static std::size_t sharedLimitBytes();

    /**
     * @brief Pages of size x size tiles over base, a null base being transparent black. budgetBytes
     * of 0 shares sharedBudget(), else the pages have a budget of their own; at least one page is
     * always held. Spilled pages go to a file in spillDirectory, the system's temporary directory
     * when empty.
     **/
    TexelPages(int size,
               BaseFill base,
               std::size_t budgetBytes = 0,
               const std::string& spillDirectory = std::string());
    ~TexelPages();

    TexelPages(const TexelPages&) = delete;
    TexelPages& operator=(const TexelPages&) = delete;

    int tileSize() const;
    int pagesPerSide() const;

    // The page holding texel (x, y) of a tile.
    static PageKey pageOf(int tile,
                          int plane,
                          int x,
                          int y);

    // The texels of the tile a page covers.
    RectI texelsOf(const PageKey& key) const;

    bool read(const PageKey& key, PageData* page, std::string* error) WARN_UNUSED_RETURN;

    // Whether read() gives key's base: no page was written there, in memory or spilled.
    bool isUnwritten(const PageKey& key) const WARN_UNUSED_RETURN;

    // Whether key's page was read or written: reading it then fills nothing from the base.
    bool holds(const PageKey& key) const WARN_UNUSED_RETURN;

    bool write(const PageKey& key, const PageData& page, std::string* error) WARN_UNUSED_RETURN;

    bool snapshot(const std::vector<PageKey>& keys, std::vector<Snapshot>* snapshots, std::string* error) WARN_UNUSED_RETURN;

    bool restore(const std::vector<Snapshot>& snapshots, std::string* error) WARN_UNUSED_RETURN;

    // A snapshot of key holding page, to restore() later; the pages are not written.
    bool snapshotOf(const PageKey& key, const PageData& page, Snapshot* snapshot, std::string* error) WARN_UNUSED_RETURN;

    /**
     * @brief Writes the painted pages of a tile's plane over rgba, size * size premultiplied RGBA
     * texels, and their touched values over touched when it is not null (size * size floats);
     * texels of pages never painted are left as they are.
     **/
    bool exportTile(int tile, int plane, float* rgba, float* touched, std::string* error) const WARN_UNUSED_RETURN;

    std::vector<PageKey> paintedPages() const;

    /**
     * @brief Every painted page, without copying any: the rows are shared until a write changes
     * them, so this costs nothing and what it hands out stays as it was.
     **/
    Painted sharePainted() const;

    // Pages that exist, in memory or spilled.
    std::size_t pageCount() const;
    // Pages this holds that are in memory, and painted pages it holds that are spilled.
    std::size_t residentPageCount() const;
    std::size_t spilledPageCount() const;

    void clear();

    /**
     * @brief The base an image file gives texels, a rectangle within a size x size tile, as
     * MaterialBake::readBaseTile() reads the whole tile: the file's pixels when it is that size,
     * else sampled bilinearly at each texel's centre with its edges clamped. Only the part of the
     * file the texels need is decoded: the file is decoded a band of 64 rows at a time, and the
     * last few bands stay cached, keyed by path and file identity, so the pages of one band cost
     * one decode and a changed file is never read from them.
     **/
    static bool readFileRegion(const std::string& path,
                               int size,
                               const RectI& texels,
                               float* rgba,
                               std::string* error) WARN_UNUSED_RETURN;

    /// The bands readFileRegion() has decoded so far.
    static std::uint64_t bandDecodeCount();

    /// What the decoded bands hold, those a reader still uses since they left the cache included.
    static std::size_t bandCacheBytes();

    static void clearBandCache();

    /**
     * @brief While one lives, the bands readFileRegion() finds or decodes on its thread stay decoded
     * for every reader, past the cache's last few, so that threads reading many rows of a file at once
     * decode each band once.
     **/
    class BandHold {
    public:
        BandHold();
        ~BandHold();
        BandHold(const BandHold&) = delete;
        BandHold& operator=(const BandHold&) = delete;

    private:
        friend class TexelPages;

        std::vector<std::shared_ptr<void>> _bands;
        BandHold* _outer;
    };

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

/**
 * @brief One byte budget over the memory painting holds that can be let go of: the resident pages
 * under TexelPages::sharedBudget(), the live textures' stored versions and, through the pages they
 * share, the undo journals. Past it, whichever was used longest ago goes first: a page spills to
 * its file (or is dropped when it only caches the base), a stored version is dropped and rendered
 * again when needed. Nothing that holds paint is ever refused, and what is in use stays even over
 * the budget: the most recent page, and the versions a frame on screen or a render reads.
 *
 * The budget is half of the physical memory the image cache leaves, so both together stay within
 * the machine whatever its size, and never less than a sixteenth of it. MT-safe; balance() takes
 * the holders' locks, so it is never called with one held.
 **/
class PaintMemory {
public:
    // The stored live-texture versions, as the budget sees them.
    struct Versions {
        std::function<std::size_t()> residentBytes;
        // When the coldest version that may be dropped was used; false when none may be.
        std::function<bool(std::uint64_t* used)> coldest;
        // Drops that version; false when none could be.
        std::function<bool()> dropColdest;
    };

    static void setVersions(const Versions& versions);

    // A stamp of when something was used, later than every stamp before it.
    static std::uint64_t now();

    static std::size_t limitBytes();

    // A limit of 0 goes back to the one the machine gives.
    static void setLimitBytes(std::size_t bytes);

    // Resident pages and stored versions together.
    static std::size_t residentBytes();

    // The pages resident under TexelPages::sharedBudget(), and when the coldest that may leave
    // memory was used (false when none may).
    static std::size_t pageBytes();
    static bool coldestPage(std::uint64_t* used);

    // Lets the coldest go until what is resident fits, or nothing more may go. A call made while
    // another balances returns at once, leaving it to that one.
    static bool balance(std::string* error = nullptr);

    // What balance() has cost since the process started: time spent letting pages go, and the pages
    // and versions it let go.
    struct BalanceStats {
        std::uint64_t ns = 0;
        std::uint64_t pagesEvicted = 0;
        std::uint64_t versionsDropped = 0;
    };

    static BalanceStats balanceStats();

private:
    static bool balanceOnce(std::string* error);
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_TexelPages_h
