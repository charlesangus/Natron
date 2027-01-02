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

#ifndef Engine_Nodes_Filter_LensAberration_h
#define Engine_Nodes_Filter_LensAberration_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <utility>
#include <vector>

#include "Engine/Nodes/Filter/BokehKernel.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

/// Which way the cat-eye's second aperture is offset: towards the frame's centre, or across.
enum class CatEyeOrientation {
    Radial,
    Tangential
};

/// The side of a grid cell, in full-resolution pixels, and the finer one of a traced lens at high quality.
constexpr double kLensCellSize = 32.;
constexpr double kLensFineCellSize = 16.;

/**
 * @brief The ratio of a traced lens's cell side to its kernels' radius that lensCellSizeFor()
 * aims for, past the base side.
 *
 * A traced kernel radius pixels across changes little over a cell much smaller than radius, so
 * a wide kernel is drawn at fewer field positions: its shape still comes from the true defocus
 * at each cell's centre, only the positions are sparser. A side a fixed fraction of the radius
 * makes a slice's kernel count fall as the square of the radius while each kernel's build grows
 * as it, so that the widest slices cost no more to build than mid-sized ones.
 **/
constexpr double kLensCellRadiusFraction = 1.;

/**
 * @brief The side, in full-resolution pixels, of the cells of a traced lens's kernels of radius
 * radius full-resolution pixels over a base grid baseCell a side: baseCell times the power of two
 * nearest radius x kLensCellRadiusFraction / baseCell, and never less than baseCell. Whole powers
 * of two put every cell's centre on a base cell's centre, the same field position bit for bit, so
 * that grids of different sides read the lens at positions they share.
 **/
double lensCellSizeFor(double baseCell, double radius) WARN_UNUSED_RETURN;

struct LensAberrationParams {
    // How far the second aperture is offset at the format's corners, in kernel radii, and
    // proportionally nearer the centre; 0 leaves every kernel whole.
    double catEye = 0.;
    // The distance from the centre, 0 at the centre and 1 at the corners, inside which no kernel is cut;
    // the offset grows from 0 there to catEye at the corners. 0 starts it at the centre.
    double catEyeStart = 0.;
    // Radial offsets narrow the bokeh across the radius, as optical vignetting does; tangential
    // ones along it, swirling the bokeh around the centre.
    CatEyeOrientation catEyeOrientation = CatEyeOrientation::Radial;
    // Channel c's circle of confusion is scaled by 1 + chromaticAberration * chromaticOffset[c],
    // red, green and blue, and by no less than 0.
    double chromaticAberration = 0.;
    double chromaticOffset[3] = { 1., 0., -1. };
    // A traced lens: every cell gets its own kernels though nothing clips them, and with
    // perChannel every colour channel is a group of its own whatever its scale.
    bool perCell = false;
    bool perChannel = false;
    // The channels that are not colour, the alpha among them, form a group of their own, as a kernel
    // that differs from every colour channel's does.
    bool otherGroup = false;
    // The side of a cell of the grid, in full-resolution pixels.
    double cellSize = kLensCellSize;
    // Multiplies the field position of every cell before the cat-eye and a traced lens read it; 0
    // gives every cell the centre's look.
    double coverage = 1.;

    bool hasCatEye() const
    {
        return std::isfinite(catEye) && (catEye > 0.);
    }

    /// The circle of confusion scale of channel bit c, 0 red, 1 green, 2 blue; any other is the green's.
    double channelScale(int c) const
    {
        const int k = ((c >= 0) && (c < 3)) ? c : 1;
        const double scale = 1. + chromaticAberration * chromaticOffset[k];

        return std::isfinite(scale) ? std::max(0., scale) : 1.;
    }

    double maxScale() const
    {
        return std::max(channelScale(0), std::max(channelScale(1), channelScale(2)));
    }

    bool hasChromatic() const
    {
        return (channelScale(0) != 1.) || (channelScale(1) != 1.) || (channelScale(2) != 1.);
    }

    bool isActive() const
    {
        return hasCatEye() || hasChromatic() || perCell || perChannel || otherGroup;
    }

    bool operator==(const LensAberrationParams& o) const
    {
        return (catEye == o.catEye) && (catEyeStart == o.catEyeStart) && (catEyeOrientation == o.catEyeOrientation) && (chromaticAberration == o.chromaticAberration)
            && std::equal(chromaticOffset, chromaticOffset + 3, o.chromaticOffset) && (perCell == o.perCell) && (perChannel == o.perChannel) && (otherGroup == o.otherGroup) && (cellSize == o.cellSize)
            && (coverage == o.coverage);
    }

    bool operator!=(const LensAberrationParams& o) const
    {
        return !(*this == o);
    }
};

/**
 * @brief The cells a render's window is cut into, columns i1 .. i1 + columns - 1 and rows j1 ..
 * j1 + rows - 1 of the lens's grid: with the cat-eye, the cells it overlaps, otherwise the one
 * cell (0, 0) that covers everything.
 **/
struct LensCells {
    int i1 = 0;
    int j1 = 0;
    int columns = 1;
    int rows = 1;
};

/**
 * @brief Rows j1 .. j2 - 1 of a window's cells, whose kernels a defocus builds together, and the
 * window's pixel rows y1 .. y2 - 1 in them.
 **/
struct LensBand {
    int j1 = 0;
    int j2 = 1;
    int y1 = 0;
    int y2 = 0;

    int cellRows() const
    {
        return j2 - j1;
    }
};

/**
 * @brief The items [*first, *end) of nItems that line handles of nLines lines, nItems spread
 * evenly over them so that any run of lines, as one thread takes it, gets its share.
 **/
inline void
spreadItems(int line,
            int nLines,
            std::size_t nItems,
            std::size_t* first,
            std::size_t* end)
{
    const std::size_t lines = (std::size_t)std::max(1, nLines);

    *first = ((std::size_t)line * nItems + lines - 1) / lines;
    *end = ((std::size_t)(line + 1) * nItems + lines - 1) / lines;
}

/**
 * @brief The lens aberrations of the defocus filters at one render scale. Engine-free, so that the
 * CPU and the GPU share it.
 *
 * The cat-eye clips every kernel by a second aperture, a disc of the kernel's radius offset as a
 * function of the position in the format. The position is constant over the cells of a grid
 * anchored at the format's centre, cellSize full-resolution pixels a side and scaled with the
 * render, so that a pixel's kernel depends neither on the render window nor on the scale. A
 * cell's position is its centre's offset from the format's centre in canonical coordinates over
 * the format's half-diagonal, 1 at the corners, its length clamped to 1 beyond them. The clip disc
 * is offset by catEye times the position, towards the centre (radial) or a quarter turn
 * counter-clockwise from that (tangential), in units of the kernel's radii, so that it squeezes
 * with an anamorphic kernel.
 *
 * Chromatic aberration scales each colour channel's circle of confusion; any other channel, the
 * alpha among them, takes the green's scale. Channels of one scale form a group, which shares its
 * kernels.
 **/
class LensAberration {
public:
    /**
     * @brief The aberrations of params over format, in full-resolution pixels of pixel aspect
     * ratio par, rendered at scale (scaleX, scaleY).
     **/
    LensAberration(const LensAberrationParams& params,
                   const RectI& format,
                   double par,
                   double scaleX,
                   double scaleY);

    /// The side of a cell, in full-resolution pixels.
    double cellSize() const
    {
        return _cellSize;
    }

    bool hasCatEye() const
    {
        return _catEye;
    }

    bool hasChromatic() const
    {
        return _nGroups > 1;
    }

    /// The circle of confusion scale of channel bit c, 0 red, 1 green, 2 blue.
    double channelScale(int c) const WARN_UNUSED_RETURN;

    /// The largest channel scale.
    double maxScale() const WARN_UNUSED_RETURN;

    /// The number of groups, 1 to 4, and the group of channel bit c and its scale.
    int groupCount() const
    {
        return _nGroups;
    }

    int groupOf(int c) const WARN_UNUSED_RETURN;
    double groupScale(int group) const WARN_UNUSED_RETURN;

    /// A bit per group that one of the n channel bits reads.
    unsigned groupsOf(const int* channelBits, int n) const WARN_UNUSED_RETURN;

    /// The grid's column and row of the pixel at x, y at the render's scale.
    int cellColumn(int x) const WARN_UNUSED_RETURN;
    int cellRow(int y) const WARN_UNUSED_RETURN;

    /// The first pixel at the render's scale of grid column i, and of grid row j.
    int columnStart(int i) const WARN_UNUSED_RETURN;
    int rowStart(int j) const WARN_UNUSED_RETURN;

    /// The cells over window.
    LensCells cells(const RectI& window) const WARN_UNUSED_RETURN;

    /**
     * @brief The position of the centre of pixel (x, y) at the render's scale in the grid, in
     * cells from the centre of cell (0, 0): cell (i, j)'s centre is at (i, j).
     **/
    void gridPosition(int x, int y, double* fx, double* fy) const;

    /**
     * @brief window's cells cut into bands of whole cell rows, bottom to top, each at least
     * minRows pixel rows high where the window allows, so that a band's rows keep the threads
     * busy. Without the cat-eye, one band of the whole window.
     **/
    std::vector<LensBand> bands(const RectI& window, int minRows) const WARN_UNUSED_RETURN;

    /// The position of the centre of cell (i, j): x right and y up, 1 at the corners.
    void cellPosition(int i, int j, double* x, double* y) const;

    /// What multiplies a cell's field position for the lens to read.
    double coverage() const
    {
        return _coverage;
    }

    /// The second aperture of cell (i, j); no clip at the format's centre or without the cat-eye.
    BokehClip clip(int i, int j) const WARN_UNUSED_RETURN;

    /// shape as cell (i, j) of channel group group draws it: its second aperture, the map's channel, and the position its front filter is shifted by.
    BokehShapeParams cellShape(const BokehShapeParams& shape, int i, int j, int group) const WARN_UNUSED_RETURN;

    /// The grid row of pixel row y: 0 without the cat-eye.
    int rowOf(int y) const
    {
        return _catEye ? cellRow(y) : 0;
    }

    /**
     * @brief Calls fn(xa, xb, i) for each piece [xa, xb) of [x1, x2) in one grid column i, left to
     * right; without the cat-eye, once for the whole range in column 0.
     **/
    template <typename F>
    void forEachSegment(int x1,
                        int x2,
                        F fn) const
    {
        if (x1 >= x2) {
            return;
        }
        if (!_catEye) {
            fn(x1, x2, 0);

            return;
        }
        int x = x1;
        for (int i = cellColumn(x1); x < x2; ++i) {
            const int end = std::min(x2, columnStart(i + 1));
            if (end > x) {
                fn(x, end, i);
                x = end;
            }
        }
    }

private:
    bool _catEye = false;
    double _coverage = 1.;
    double _amount = 0.;
    double _start = 0.;
    CatEyeOrientation _orientation = CatEyeOrientation::Radial;
    double _scales[3] = { 1., 1., 1. };
    int _groupOfChannel[3] = { 0, 0, 0 };
    int _groupOfOther = 0;
    double _groupScales[4] = { 1., 1., 1., 1. };
    int _nGroups = 1;
    // The format's centre in full-resolution pixels, its canonical half-diagonal, and the scale.
    double _cellSize = kLensCellSize;
    double _centreX = 0.;
    double _centreY = 0.;
    double _halfDiagonal = 1.;
    double _par = 1.;
    double _scaleX = 1.;
    double _scaleY = 1.;
};

/**
 * @brief Where a cell's kernel centres its light, in pixels of the kernel's offsets, and how far
 * its runs may be moved, loX .. hiX and loY .. hiY, so that they stay within the halo they were
 * cropped to and a render reads the same pixels whatever its window.
 **/
struct LensCellCentre {
    double x = 0.;
    double y = 0.;
    int loX = 0;
    int hiX = 0;
    int loY = 0;
    int hiY = 0;
};

/**
 * @brief A kernel's weights as one dense block, row by row from dy = -haloY, each row from
 * dx = -haloX, with the centre lensCellCentre() gives its runs.
 **/
struct BokehDenseKernel {
    int haloX = 0;
    int haloY = 0;
    std::vector<float> weights;
    LensCellCentre centre;

    int width() const
    {
        return 2 * haloX + 1;
    }

    int height() const
    {
        return 2 * haloY + 1;
    }
};

/**
 * @brief The runs of BokehKernel::gatherKernel() by shape, radii and clip, of
 * BokehKernel::fromImage() by image, radii and clip, and of BokehKernel::fromTraced() by
 * everything that shapes them, kept across renders. Past budget bytes of runs it drops the least
 * recently used, so that a frame needing more kernels than that rebuilds them rather than holding
 * them all, and renders of different shapes keep each other's. Concurrent requests for one kernel
 * build it once, the others waiting for that build.
 **/
class BokehRunCache {
public:
    using Runs = std::shared_ptr<const std::vector<BokehRun>>;
    using Dense = std::shared_ptr<const BokehDenseKernel>;

    static constexpr std::size_t kDefaultBudget = (std::size_t)64 << 20;

    explicit BokehRunCache(std::size_t budget = kDefaultBudget)
        : _budget(budget)
    {
    }

    /// The cache every node shares, its budget a sixteenth of the system's memory, at least kDefaultBudget.
    static const std::shared_ptr<BokehRunCache>& shared() WARN_UNUSED_RETURN;

    /// The runs of shape's gatherKernel() at the radii, built on a miss outside the lock.
    Runs runs(const BokehShapeParams& shape, double radiusX, double radiusY) WARN_UNUSED_RETURN;

    /**
     * @brief The runs of fromImage() of the width x height values at the radii with clip, built on
     * a miss outside the lock. hash is imageHash() of the values: with the size, what tells
     * images apart.
     **/
    Runs imageRuns(const float* values,
                   int width,
                   int height,
                   uint64_t hash,
                   double radiusX,
                   double radiusY,
                   const BokehClip& clip) WARN_UNUSED_RETURN;

    /// What a traced kernel is built from besides its iris and thin-lens radii, compared bit for bit.
    struct TracedKey {
        /// LensTrace::LensTable::serial() of the lens's table.
        uint64_t table = 0;
        int channel = 0;
        /// The table lookup's relative defocus and field radius.
        double u = 0.;
        double rho = 0.;
        /// The scale of the lookup's map and shift to the requested stop.
        double stopScale = 1.;
        /// The lobes' placement, which a table's serial does not hold: the lobe angle, whether the
        /// lobes face the centre and the field radius that blends them there, all 0 without lobes.
        double lobeAngle = 0.;
        bool lobesFaceCenter = false;
        double lobeFrameRadius = 0.;
        /// The pupil phase image a lookup moves the mesh by, which a table's serial does not hold
        /// either: its strength, size and image, all 0 without one.
        double phaseStrength = 0.;
        double phaseSize = 0.;
        uint64_t phaseHash = 0;
        int phaseWidth = 0;
        int phaseHeight = 0;
        BokehTracedParams traced;
    };

    /**
     * @brief The runs of a traced kernel of iris shape at the radii, keyed by traced and built by
     * build on a miss, outside the lock. A request that waits on another's build of the same
     * kernel polls cancelled and returns null once it answers true.
     **/
    Runs tracedRuns(const BokehShapeParams& shape,
                    double radiusX,
                    double radiusY,
                    const TracedKey& traced,
                    const std::function<std::vector<BokehRun>()>& build,
                    const std::function<bool()>& cancelled = {}) WARN_UNUSED_RETURN;

    /**
     * @brief The dense exact weights of a traced kernel, as tracedRuns() keeps its runs: keyed by
     * traced, except that its fastRounding, which only rounds runs, does not tell dense kernels
     * apart, and built by build on a miss, outside the lock. A request that waits on another's
     * build polls cancelled and returns null once it answers true; a build that throws is not kept.
     **/
    Dense tracedDense(const BokehShapeParams& shape,
                      double radiusX,
                      double radiusY,
                      const TracedKey& traced,
                      const std::function<BokehDenseKernel()>& build,
                      const std::function<bool()>& cancelled = {}) WARN_UNUSED_RETURN;

    /// A hash of the bits of width x height values.
    static uint64_t imageHash(const float* values, int width, int height) WARN_UNUSED_RETURN;

    /// The bytes an entry of runs counts against the budget.
    static std::size_t entryBytes(const std::vector<BokehRun>& runs) WARN_UNUSED_RETURN;

    /// The bytes an entry of a dense kernel counts against the budget.
    static std::size_t entryBytes(const BokehDenseKernel& dense) WARN_UNUSED_RETURN;

    /// Kernels built so far, on misses.
    std::size_t buildCount() const
    {
        return _builds.load();
    }

private:
    struct Key {
        // An image kernel's shape is BokehShape::Image with every other parameter at its default.
        BokehShapeParams shape;
        bool image = false;
        uint64_t imageHash = 0;
        int imageWidth = 0;
        int imageHeight = 0;
        double radiusX = 0.;
        double radiusY = 0.;
        bool traced = false;
        bool dense = false;
        TracedKey tracedKey;
    };

    struct KeyLess {
        bool operator()(const Key& a, const Key& b) const;
    };

    // An entry holds runs, or a dense kernel for a dense key.
    struct Value {
        Runs runs;
        Dense dense;
    };

    struct Entry {
        Key key;
        Value value;
        std::size_t bytes = 0;
    };

    Value lookup(const Key& key,
                 const std::function<Value()>& build,
                 const std::function<bool()>& cancelled = {});

    Runs lookupRuns(const Key& key,
                    const std::function<std::vector<BokehRun>()>& build,
                    const std::function<bool()>& cancelled = {});

    std::mutex _mutex;
    std::size_t _budget;
    std::size_t _bytes = 0;
    std::atomic<std::size_t> _builds { 0 };
    // Most recently used first.
    std::list<Entry> _entries;
    std::map<Key, std::list<Entry>::iterator, KeyLess> _index;
    // The kernels being built, for the requests that arrive meanwhile.
    std::map<Key, std::shared_future<Value>, KeyLess> _building;
};

/// The centre of the runs of a kernel cropped to capX x capY.
LensCellCentre lensCellCentre(const std::vector<BokehRun>& runs, int capX, int capY) WARN_UNUSED_RETURN;

/**
 * @brief The kernels' runs of one band of a window's cells at a time, by group, band cell row and
 * column: what a defocus holds while it gathers the band, so that a frame never holds all its
 * cells' kernels at once. With a margin of 1 it also holds the ring of cells around the band, and
 * each kernel's centre, for lensBlendGatherRow().
 **/
struct LensBandRuns {
    LensCells cells;
    int groups = 1;
    int margin = 0;
    std::vector<BokehRunCache::Runs> runs;
    std::vector<LensCellCentre> centres;

    int heldColumns() const
    {
        return cells.columns + 2 * margin;
    }

    int heldRows(const LensBand& band) const
    {
        return band.cellRows() + 2 * margin;
    }

    std::size_t size(const LensBand& band) const
    {
        return (std::size_t)groups * (std::size_t)heldRows(band) * (std::size_t)heldColumns();
    }

    /// Room for the largest of bands.
    void reserve(const std::vector<LensBand>& bands)
    {
        std::size_t largest = 0;
        for (const LensBand& band : bands) {
            largest = std::max(largest, size(band));
        }
        runs.assign(largest, BokehRunCache::Runs());
        centres.assign(margin > 0 ? largest : 0, LensCellCentre());
    }

    /// The group and cell of band's kernel k, k < size(band).
    void item(const LensBand& band,
              std::size_t k,
              int* group,
              int* i,
              int* j) const
    {
        const std::size_t columns = (std::size_t)heldColumns();
        const std::size_t rows = (std::size_t)heldRows(band);
        const std::size_t rest = k / columns;
        *i = cells.i1 - margin + (int)(k % columns);
        *j = band.j1 - margin + (int)(rest % rows);
        *group = (int)(rest / rows);
    }

    std::size_t index(const LensBand& band,
                      int group,
                      int i,
                      int j) const
    {
        return ((std::size_t)group * (std::size_t)heldRows(band) + (std::size_t)(j - band.j1 + margin)) * (std::size_t)heldColumns() + (std::size_t)(i - cells.i1 + margin);
    }

    /// The runs of group's kernel in cell (i, j) of band, built.
    const std::vector<BokehRun>& at(const LensBand& band,
                                    int group,
                                    int i,
                                    int j) const
    {
        return *runs[index(band, group, i, j)];
    }
};

/**
 * @brief The space lensBlendGatherRow() works in for a row of up to n pixels, kept by a worker
 * across rows.
 **/
struct LensBlendScratch {
    explicit LensBlendScratch(std::size_t n);

    std::vector<double> acc;
    std::vector<double> sum;
    std::vector<float> gathered;
    std::vector<float> weight;
    std::vector<int> key;
    std::vector<int> moveX;
};

/**
 * @brief bokehGatherRow() of row y over [x1, x2) of the band's cells with the kernels of
 * group, for kernels whose light moves from cell to cell: dst gets the gather of each pixel's
 * cell kernel moved to the centre the four nearest cells' centres give at the pixel, and within
 * kLensBlendBand cells of a cell edge a blend of the neighbouring cells' gathers so moved. runs
 * holds a margin of 1. originX, originY is the pixel at the tables' (0, 0) at the render's scale.
 **/
void lensBlendGatherRow(const LensAberration& lens,
                        const LensBandRuns& runs,
                        const LensBand& band,
                        int group,
                        const double* tables,
                        int width,
                        int height,
                        int originX,
                        int originY,
                        int y,
                        int x1,
                        int x2,
                        EdgeMode edgeMode,
                        LensBlendScratch* scratch,
                        float* dst);

/**
 * @brief What lensBlendRow() reads a cell's kernel through: into dst[0 .. x2 - x1), the gather of
 * group's kernel of cell (i, j) at row y - dy, pixel x read at x - moveX[x - x1].
 **/
using LensBlendGather = std::function<void(int i, int j, int dy, int x1, int x2, const int* moveX, float* dst)>;

/**
 * @brief lensBlendGatherRow() with each cell's gather read through gather, which may use
 * scratch's acc but nothing else of it: the same cells, moves and weights.
 **/
void lensBlendRow(const LensAberration& lens,
                  const LensBandRuns& runs,
                  const LensBand& band,
                  int group,
                  int originX,
                  int originY,
                  int y,
                  int x1,
                  int x2,
                  LensBlendScratch* scratch,
                  const LensBlendGather& gather,
                  float* dst);

/**
 * @brief The smallest rect of area's pixels holding every pixel of band's rows that
 * lensBlendRow() reads cell (i, j)'s gather for, empty when it reads none: area at the tables'
 * coordinates, originX, originY their (0, 0) at the render's scale.
 **/
RectI lensBlendCellRect(const LensAberration& lens,
                        const LensBandRuns& runs,
                        const LensBand& band,
                        int i,
                        int j,
                        int originX,
                        int originY,
                        const RectI& area) WARN_UNUSED_RETURN;

/// The width, in cells, of the strip across each cell edge in which lensBlendGatherRow() blends.
constexpr double kLensBlendBand = 0.4;

/**
 * @brief Appends band's kernels to words, the uint buffer a GPU gather reads: from *table,
 * lensRunTableWords() words per kernel in LensBandRuns order, the word index of its first run and
 * its run count, 0 for a null kernel, and with a margin its centre: x and y as float bits, then
 * loX, hiX, loY and hiY; then the runs, four words each: dy, dx0, length and the weight's bits, a
 * kernel several cells share stored once. The caller checks that words stays within 32-bit indices.
 **/
void appendLensRunTable(const LensBandRuns& runs,
                        const LensBand& band,
                        std::vector<uint32_t>* words,
                        std::size_t* table);

inline std::size_t
lensRunTableWords(const LensBandRuns& runs)
{
    return (runs.margin > 0) ? 8 : 2;
}

/**
 * @brief The bytes of a GPU upload of run tables, tallied while their kernels are built on several
 * threads: from bytes outside the runs, plus each kernel's runs once per table, as
 * appendLensRunTable() stores them. Once the tally passes limit the upload cannot fit, and the
 * build can stop.
 **/
class LensRunTally {
public:
    LensRunTally(uint64_t bytes,
                 uint64_t limit)
        : _bytes(bytes)
        , _limit(limit)
        , _over(bytes > limit)
    {
    }

    /// Counts kernel in table.
    void add(std::size_t table, const BokehRunCache::Runs& kernel);

    bool over() const
    {
        return _over.load(std::memory_order_relaxed);
    }

    /// The bytes counted so far.
    uint64_t bytes()
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        return _bytes;
    }

private:
    std::mutex _mutex;
    std::set<std::pair<std::size_t, const std::vector<BokehRun>*>> _stored;
    uint64_t _bytes;
    uint64_t _limit;
    std::atomic<bool> _over;
};

/**
 * @brief Appends to words, from *columnMap, the column of cells of each pixel column of output,
 * counted from cells.i1, and from *rowMap the row of cells of each pixel row, from cells.j1.
 **/
void appendLensCellMaps(const LensAberration& lens,
                        const LensCells& cells,
                        const RectI& output,
                        std::vector<uint32_t>* words,
                        std::size_t* columnMap,
                        std::size_t* rowMap);

/**
 * @brief The maps of a GPU gather that blends as lensBlendGatherRow() does, appended to words:
 * from *columnMap, three words per pixel column of output, the held column i0 of the cell to its
 * lower left counted from cells.i1 - 1, then the column's fraction tx of the way to the next cell
 * and its band weight bx as float bits; from *rowMap the same per pixel row, from cells.j1 - 1.
 * cells are those of the window output is, which runs holds with a margin of 1.
 **/
void appendLensBlendMaps(const LensAberration& lens,
                         const LensCells& cells,
                         const RectI& output,
                         std::vector<uint32_t>* words,
                         std::size_t* columnMap,
                         std::size_t* rowMap);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_LensAberration_h
