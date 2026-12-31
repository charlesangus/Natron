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

#include "ProjectColorManagement.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <exception>
#include <limits>
#include <mutex>
#include <sstream>
#include <thread>
#include <utility>

#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QString>

#include <OpenColorIO/OpenColorAppHelpers.h>

#include "Global/FloatingPointExceptions.h"

#include "Engine/Hash64.h"

NATRON_NAMESPACE_ENTER

namespace OCIO = OCIO_NAMESPACE;

namespace {
const char* const kURIPrefix = "ocio://";
const char* const kCustomConfigName = "Custom config";
const char* const kColorPickingRole = "color_picking";
const char* const kCieXyzD65InterchangeRole = "cie_xyz_d65_interchange";

// Rec. 709, used when neither the working-to-XYZ matrix nor the config's own luma coefficients
// are available.
const double kRec709Luma[3] = { 0.2126, 0.7152, 0.0722 };

bool
isURI(const std::string& source)
{
    return source.compare(0, std::char_traits<char>::length(kURIPrefix), kURIPrefix) == 0;
}

std::string
fromCString(const char* s)
{
    return s ? std::string(s) : std::string();
}
}

class EightBitDisplayLut {
public:
    static std::shared_ptr<const EightBitDisplayLut> bake(const OCIO::ConstCPUProcessorRcPtr& cpu);

    void apply(const OCIO::CPUProcessor& cpu, float* rgba, int width) const;

private:
    static constexpr int kSize = 65;
    static constexpr int kCells = kSize - 1;

    EightBitDisplayLut();

    float shape(float x) const
    {
        return (x > _break) ? (std::log2(x) - _log2Min) * _invLog2Range : _shapedBreak + (x - _break) * _linearSlope;
    }

    float unshape(float s) const
    {
        return (s > _shapedBreak) ? std::exp2(s * _log2Range + _log2Min) : _break + (s - _shapedBreak) / _linearSlope;
    }

    void interpolate(const float shaped[3], float out[3], int* cell) const;

    bool evaluateGrid(const OCIO::CPUProcessor& cpu);
    void checkCells(const OCIO::CPUProcessor& cpu);

    float _log2Min;
    float _log2Range;
    float _invLog2Range;
    float _break;
    float _shapedBreak;
    float _linearSlope;
    float _domainMin;
    float _domainMax;
    std::vector<float> _lut;
    std::vector<unsigned char> _cellNeedsExact;
};

namespace {
// Pixels go through the LUT only where it stays this close to the processor, so that rounding to
// 8 bits moves them by at most one code value.
const float kEightBitTolerance = 0.35f / 255.f;

// The LUT path costs about 60 ns per pixel; a cheaper processor runs exact.
const double kSlowProcessorNanosecondsPerPixel = 150.;

// Rethrows, after every thread has joined, the first exception any call to f threw; the
// remaining indices are skipped once one has failed.
template <typename F>
void
runInParallel(int count, const F& f)
{
    const int nThreads = std::max(1, std::min(count, (int)std::thread::hardware_concurrency()));
    std::atomic<int> next(0);
    std::atomic<bool> failed(false);
    std::mutex errorMutex;
    std::exception_ptr error;
    const auto work = [&]() {
        try {
            for (int i = next++; (i < count) && !failed; i = next++) {
                f(i);
            }
        } catch (...) {
            std::lock_guard<std::mutex> lock(errorMutex);
            if (!error) {
                error = std::current_exception();
            }
            failed = true;
        }
    };
    std::vector<std::thread> threads;
    try {
        // Reserved up front so a failed reallocation cannot destroy a running temporary thread, which would terminate.
        threads.reserve(nThreads - 1);
        for (int t = 1; t < nThreads; ++t) {
            threads.emplace_back(work);
        }
    } catch (...) {
        std::lock_guard<std::mutex> lock(errorMutex);
        if (!error) {
            error = std::current_exception();
        }
        failed = true;
    }
    work();
    for (std::size_t t = 0; t < threads.size(); ++t) {
        threads[t].join();
    }
    if (error) {
        std::rethrow_exception(error);
    }
}
}

EightBitDisplayLut::EightBitDisplayLut()
    : _log2Min(-10.f)
    , _log2Range(18.f)
    , _invLog2Range(1.f / 18.f)
    , _break(std::exp2(-8.f))
    , _shapedBreak(2.f / 18.f)
    , _linearSlope(1.f / (18.f * std::exp2(-8.f) * std::log(2.f)))
    , _domainMin(0.f)
    , _domainMax(0.f)
    , _lut(3 * kSize * kSize * kSize)
    , _cellNeedsExact(kCells * kCells * kCells, 0)
{
    _domainMin = unshape(0.f);
    _domainMax = unshape(1.f);
}

void
EightBitDisplayLut::interpolate(const float shaped[3],
                                float out[3],
                                int* cell) const
{
    int i[3];
    float f[3];
    for (int k = 0; k < 3; ++k) {
        const float pos = shaped[k] * kCells;
        i[k] = std::min((int)pos, kCells - 1);
        f[k] = pos - i[k];
    }
    *cell = (i[2] * kCells + i[1]) * kCells + i[0];

    const int dr = 3;
    const int dg = 3 * kSize;
    const int db = 3 * kSize * kSize;
    const float* c000 = &_lut[3 * ((i[2] * kSize + i[1]) * kSize + i[0])];
    const float* c111 = c000 + dr + dg + db;
    const float fr = f[0];
    const float fg = f[1];
    const float fb = f[2];
    const float* c1;
    const float* c2;
    float w0, w1, w2, w3;
    if (fr > fg) {
        if (fg > fb) {
            c1 = c000 + dr;
            c2 = c000 + dr + dg;
            w0 = 1.f - fr;
            w1 = fr - fg;
            w2 = fg - fb;
            w3 = fb;
        } else if (fr > fb) {
            c1 = c000 + dr;
            c2 = c000 + dr + db;
            w0 = 1.f - fr;
            w1 = fr - fb;
            w2 = fb - fg;
            w3 = fg;
        } else {
            c1 = c000 + db;
            c2 = c000 + dr + db;
            w0 = 1.f - fb;
            w1 = fb - fr;
            w2 = fr - fg;
            w3 = fg;
        }
    } else {
        if (fb > fg) {
            c1 = c000 + db;
            c2 = c000 + dg + db;
            w0 = 1.f - fb;
            w1 = fb - fg;
            w2 = fg - fr;
            w3 = fr;
        } else if (fb > fr) {
            c1 = c000 + dg;
            c2 = c000 + dg + db;
            w0 = 1.f - fg;
            w1 = fg - fb;
            w2 = fb - fr;
            w3 = fr;
        } else {
            c1 = c000 + dg;
            c2 = c000 + dr + dg;
            w0 = 1.f - fg;
            w1 = fg - fr;
            w2 = fr - fb;
            w3 = fb;
        }
    }
    for (int k = 0; k < 3; ++k) {
        out[k] = w0 * c000[k] + w1 * c1[k] + w2 * c2[k] + w3 * c111[k];
    }
}

bool
EightBitDisplayLut::evaluateGrid(const OCIO::CPUProcessor& cpu)
{
    const int slab = kSize * kSize;
    std::vector<std::vector<float>> buffers(kSize);
    const auto fillSlab = [&](int b) {
        std::vector<float>& buf = buffers[b];
        buf.resize(4 * slab);
        for (int g = 0; g < kSize; ++g) {
            for (int r = 0; r < kSize; ++r) {
                float* p = &buf[4 * (g * kSize + r)];
                p[0] = unshape(r / (float)kCells);
                p[1] = unshape(g / (float)kCells);
                p[2] = unshape(b / (float)kCells);
                p[3] = 1.f;
            }
        }
        OCIO::PackedImageDesc desc(&buf[0], slab, 1, 4);
        cpu.apply(desc);
        float* dst = &_lut[3 * slab * b];
        for (int i = 0; i < slab; ++i) {
            dst[3 * i] = buf[4 * i];
            dst[3 * i + 1] = buf[4 * i + 1];
            dst[3 * i + 2] = buf[4 * i + 2];
        }
        std::vector<float>().swap(buf);
    };

    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    fillSlab(0);
    const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
    if (ns / slab < kSlowProcessorNanosecondsPerPixel) {
        return false;
    }
    runInParallel(kSize - 1, [&](int i) { fillSlab(i + 1); });

    return true;
}

void
EightBitDisplayLut::checkCells(const OCIO::CPUProcessor& cpu)
{
    // Sample points inside a cell, as fractions of its size: the centre, then one point inside
    // each of the six tetrahedra that the interpolation splits the cell into.
    static const float kSamples[7][3] = {
        { 0.5f, 0.5f, 0.5f },
        { 0.75f, 0.25f, 0.25f },
        { 0.25f, 0.75f, 0.25f },
        { 0.25f, 0.25f, 0.75f },
        { 0.75f, 0.75f, 0.25f },
        { 0.75f, 0.25f, 0.75f },
        { 0.25f, 0.75f, 0.75f }
    };
    const int nSamples = 7;
    const int slab = kCells * kCells;

    runInParallel(kCells, [&](int b) {
        std::vector<float> shapedIn(3 * slab * nSamples);
        std::vector<float> values(4 * slab * nSamples);
        for (int g = 0; g < kCells; ++g) {
            for (int r = 0; r < kCells; ++r) {
                for (int s = 0; s < nSamples; ++s) {
                    const int idx = (g * kCells + r) * nSamples + s;
                    float* sh = &shapedIn[3 * idx];
                    sh[0] = (r + kSamples[s][0]) / kCells;
                    sh[1] = (g + kSamples[s][1]) / kCells;
                    sh[2] = (b + kSamples[s][2]) / kCells;
                    float* p = &values[4 * idx];
                    p[0] = unshape(sh[0]);
                    p[1] = unshape(sh[1]);
                    p[2] = unshape(sh[2]);
                    p[3] = 1.f;
                }
            }
        }
        OCIO::PackedImageDesc desc(&values[0], slab * nSamples, 1, 4);
        cpu.apply(desc);
        for (int c = 0; c < slab; ++c) {
            const int g = c / kCells;
            const int r = c % kCells;
            // Comparing clamped values would let the samples of a cell that crosses 0 or 1 all land where both sides
            // clamp to the same bound, hiding the error between them, so a channel is compared unclamped unless every
            // corner and sample of the cell is on one side of the display range, where any error clamps away.
            bool allAbove[3] = { true, true, true };
            bool allBelow[3] = { true, true, true };
            for (int corner = 0; corner < 8; ++corner) {
                const float* v = &_lut[3 * (((b + (corner >> 2)) * kSize + g + ((corner >> 1) & 1)) * kSize + r + (corner & 1))];
                for (int k = 0; k < 3; ++k) {
                    allAbove[k] = allAbove[k] && (v[k] >= 1.f);
                    allBelow[k] = allBelow[k] && (v[k] <= 0.f);
                }
            }
            for (int s = 0; s < nSamples; ++s) {
                const float* v = &values[4 * (c * nSamples + s)];
                for (int k = 0; k < 3; ++k) {
                    allAbove[k] = allAbove[k] && (v[k] >= 1.f);
                    allBelow[k] = allBelow[k] && (v[k] <= 0.f);
                }
            }
            bool close = true;
            for (int s = 0; s < nSamples && close; ++s) {
                const int idx = c * nSamples + s;
                float approx[3];
                int cell;
                interpolate(&shapedIn[3 * idx], approx, &cell);
                for (int k = 0; k < 3; ++k) {
                    if (allAbove[k] || allBelow[k]) {
                        continue;
                    }
                    if (!(std::fabs(values[4 * idx + k] - approx[k]) <= kEightBitTolerance)) {
                        close = false;
                    }
                }
            }
            _cellNeedsExact[b * slab + c] = close ? 0 : 1;
        }
    });
}

std::shared_ptr<const EightBitDisplayLut>
EightBitDisplayLut::bake(const OCIO::ConstCPUProcessorRcPtr& cpu)
{
    if (!cpu || cpu->isNoOp()) {
        return std::shared_ptr<const EightBitDisplayLut>();
    }
    try {
        std::shared_ptr<EightBitDisplayLut> lut(new EightBitDisplayLut);
        if (!lut->evaluateGrid(*cpu)) {
            return std::shared_ptr<const EightBitDisplayLut>();
        }
        lut->checkCells(*cpu);

        return lut;
    } catch (const std::exception& e) {
        qDebug() << "EightBitDisplayLut::bake:" << e.what();

        return std::shared_ptr<const EightBitDisplayLut>();
    } catch (...) {
        return std::shared_ptr<const EightBitDisplayLut>();
    }
}

void
EightBitDisplayLut::apply(const OCIO::CPUProcessor& cpu,
                          float* rgba,
                          int width) const
{
    std::vector<int> exactPixels;
    std::vector<float> exactValues;
    for (int x = 0; x < width; ++x) {
        float* p = rgba + 4 * x;
        bool inDomain = true;
        float shaped[3];
        for (int k = 0; k < 3; ++k) {
            if (!(p[k] >= _domainMin && p[k] <= _domainMax)) {
                inDomain = false;
                break;
            }
            shaped[k] = std::min(std::max(shape(p[k]), 0.f), 1.f);
        }
        if (inDomain) {
            float out[3];
            int cell;
            interpolate(shaped, out, &cell);
            if (!_cellNeedsExact[cell]) {
                p[0] = out[0];
                p[1] = out[1];
                p[2] = out[2];
                continue;
            }
        }
        exactPixels.push_back(x);
        exactValues.insert(exactValues.end(), p, p + 4);
    }
    if (exactPixels.empty()) {
        return;
    }
    OCIO::PackedImageDesc desc(&exactValues[0], (long)exactPixels.size(), 1, 4);
    cpu.apply(desc);
    for (std::size_t i = 0; i < exactPixels.size(); ++i) {
        float* p = rgba + 4 * exactPixels[i];
        p[0] = exactValues[4 * i];
        p[1] = exactValues[4 * i + 1];
        p[2] = exactValues[4 * i + 2];
    }
}

ProjectColorManagement::ProjectColorManagement()
    : _mutex()
    , _config()
    , _source()
    , _directory()
    , _workingSpace()
    , _workingToPicking()
    , _pickingToWorking()
    , _displayCache()
    , _conversionCache()
    , _transformLru()
    , _transformCache()
    , _workingToXYZValid(false)
    , _workingToXYZMatrix()
    , _workingLuma()
    , _callbacksMutex()
    , _callbacks()
    , _nextCallbackId(1)
{
    for (int i = 0; i < 3; ++i) {
        _workingLuma[i] = kRec709Luma[i];
    }
}

ProjectColorManagement::~ProjectColorManagement()
{
}

ProjectColorManagement::LoadErrorEnum
ProjectColorManagement::load(const std::string& source,
                             const std::string& baseDir,
                             std::string* error)
{
    std::string resolved = source;
    std::string directory;
    if (!isURI(source)) {
        QFileInfo info(QString::fromStdString(source));
        if (info.isRelative() && !baseDir.empty()) {
            info.setFile(QDir(QString::fromStdString(baseDir)), QString::fromStdString(source));
        }
        if (!info.isFile()) {
            if (error) {
                *error = "OpenColorIO config file not found: " + info.absoluteFilePath().toStdString();
            }

            return eLoadErrorNoSuchFile;
        }
        resolved = info.absoluteFilePath().toStdString();
        directory = info.absolutePath().toStdString();
    }

    OCIO::ConstConfigRcPtr config;
    try {
        config = OCIO::Config::CreateFromFile(resolved.c_str());
    } catch (const std::exception& e) {
        if (error) {
            *error = e.what();
        }

        return eLoadErrorOCIO;
    }
    if (!config) {
        if (error) {
            *error = "OpenColorIO could not load the config " + resolved;
        }

        return eLoadErrorOCIO;
    }

    {
        QMutexLocker k(&_mutex);
        _config = config;
        _source = resolved;
        _directory = directory;
        _displayCache.clear();
        _conversionCache.clear();
        _transformCache.clear();
        _transformLru.clear();
    }
    rebuildPickingProcessors();
    rebuildWorkingColorimetry();

    return eLoadErrorNone;
}

std::string
ProjectColorManagement::getConfigSource() const
{
    QMutexLocker k(&_mutex);

    return _source;
}

std::string
ProjectColorManagement::getConfigDirectory() const
{
    QMutexLocker k(&_mutex);

    return _directory;
}

OCIO::ConstConfigRcPtr
ProjectColorManagement::getConfig() const
{
    QMutexLocker k(&_mutex);

    return _config;
}

std::vector<std::string>
ProjectColorManagement::getColorSpaces() const
{
    std::vector<std::string> ret;
    OCIO::ConstConfigRcPtr config = getConfig();
    if (!config) {
        return ret;
    }
    const int n = config->getNumColorSpaces(OCIO::SEARCH_REFERENCE_SPACE_ALL, OCIO::COLORSPACE_ACTIVE);
    for (int i = 0; i < n; ++i) {
        ret.push_back(fromCString(config->getColorSpaceNameByIndex(OCIO::SEARCH_REFERENCE_SPACE_ALL, OCIO::COLORSPACE_ACTIVE, i)));
    }

    return ret;
}

std::vector<std::string>
ProjectColorManagement::getRoles() const
{
    std::vector<std::string> ret;
    OCIO::ConstConfigRcPtr config = getConfig();
    if (!config) {
        return ret;
    }
    const int n = config->getNumRoles();
    for (int i = 0; i < n; ++i) {
        ret.push_back(fromCString(config->getRoleName(i)));
    }

    return ret;
}

std::vector<std::string>
ProjectColorManagement::getDisplays() const
{
    std::vector<std::string> ret;
    OCIO::ConstConfigRcPtr config = getConfig();
    if (!config) {
        return ret;
    }
    const int n = config->getNumDisplays();
    for (int i = 0; i < n; ++i) {
        ret.push_back(fromCString(config->getDisplay(i)));
    }

    return ret;
}

std::vector<std::string>
ProjectColorManagement::getViews(const std::string& display) const
{
    std::vector<std::string> ret;
    OCIO::ConstConfigRcPtr config = getConfig();
    if (!config) {
        return ret;
    }
    const int n = config->getNumViews(display.c_str());
    for (int i = 0; i < n; ++i) {
        ret.push_back(fromCString(config->getView(display.c_str(), i)));
    }

    return ret;
}

std::vector<std::string>
ProjectColorManagement::getLooks() const
{
    std::vector<std::string> ret;
    OCIO::ConstConfigRcPtr config = getConfig();
    if (!config) {
        return ret;
    }
    const int n = config->getNumLooks();
    for (int i = 0; i < n; ++i) {
        ret.push_back(fromCString(config->getLookNameByIndex(i)));
    }

    return ret;
}

std::string
ProjectColorManagement::getDefaultDisplay() const
{
    OCIO::ConstConfigRcPtr config = getConfig();

    return config ? fromCString(config->getDefaultDisplay()) : std::string();
}

std::string
ProjectColorManagement::getDefaultView(const std::string& display) const
{
    OCIO::ConstConfigRcPtr config = getConfig();

    return config ? fromCString(config->getDefaultView(display.c_str())) : std::string();
}

std::string
ProjectColorManagement::resolveRoleOrName(const std::string& roleOrName) const
{
    OCIO::ConstConfigRcPtr config = getConfig();
    if (!config || roleOrName.empty()) {
        return std::string();
    }
    OCIO::ConstColorSpaceRcPtr cs = config->getColorSpace(roleOrName.c_str());

    return cs ? fromCString(cs->getName()) : std::string();
}

ProjectColorManagement::DisplayProcessorPtr
ProjectColorManagement::getNoOpDisplayProcessor()
{
    static const DisplayProcessorPtr noOp = []() {
        std::shared_ptr<DisplayProcessor> result = std::make_shared<DisplayProcessor>();
        const boost_adaptbx::floating_point::FpTrapGuard fpGuard;
        const OCIO::ConstConfigRcPtr config = OCIO::Config::CreateRaw();
        result->processor = config->getProcessor(OCIO::GroupTransform::Create());
        result->cpu = result->processor->getOptimizedCPUProcessor(OCIO::BIT_DEPTH_F32, OCIO::BIT_DEPTH_F32, OCIO::OPTIMIZATION_DEFAULT);
        result->cacheID = result->processor->getCacheID();
        Hash64 hash;
        Hash64_appendQString(&hash, QString::fromStdString(result->cacheID));
        hash.computeHash();
        result->cacheHash = hash.value();

        return DisplayProcessorPtr(result);
    }();

    return noOp;
}

ProjectColorManagement::DisplayProcessorPtr
ProjectColorManagement::getDisplayProcessor(const std::string& src,
                                            const std::string& display,
                                            const std::string& view,
                                            const std::string& look,
                                            std::string* error) const
{
    const std::string key = src + "|" + display + "|" + view + "|" + look;
    OCIO::ConstConfigRcPtr config;
    bool builtinConfig = false;
    {
        QMutexLocker k(&_mutex);
        std::map<std::string, DisplayProcessorPtr>::const_iterator it = _displayCache.find(key);
        if (it != _displayCache.end()) {
            return it->second;
        }
        config = _config;
        builtinConfig = isURI(_source);
    }
    if (!config) {
        if (error) {
            *error = "No OpenColorIO config is loaded";
        }

        return DisplayProcessorPtr();
    }

    std::shared_ptr<DisplayProcessor> result = std::make_shared<DisplayProcessor>();
    result->eightBitLutAllowed = builtinConfig;
    try {
        OCIO::DisplayViewTransformRcPtr transform = OCIO::DisplayViewTransform::Create();
        transform->setSrc(src.c_str());
        transform->setDisplay(display.c_str());
        transform->setView(view.c_str());

        OCIO::LegacyViewingPipelineRcPtr pipeline = OCIO::LegacyViewingPipeline::Create();
        pipeline->setDisplayViewTransform(transform);
        if (!look.empty()) {
            pipeline->setLooksOverrideEnabled(true);
            pipeline->setLooksOverride(look.c_str());
        }

        const boost_adaptbx::floating_point::FpTrapGuard fpGuard;
        result->processor = pipeline->getProcessor(config);
        result->cpu = result->processor->getOptimizedCPUProcessor(OCIO::BIT_DEPTH_F32, OCIO::BIT_DEPTH_F32, OCIO::OPTIMIZATION_DEFAULT);
        result->cacheID = result->processor->getCacheID();
    } catch (const std::exception& e) {
        if (error) {
            *error = e.what();
        }

        return DisplayProcessorPtr();
    }

    Hash64 hash;
    Hash64_appendQString(&hash, QString::fromStdString(result->cacheID));
    hash.computeHash();
    result->cacheHash = hash.value();

    DisplayProcessorPtr shared = result;
    QMutexLocker k(&_mutex);
    if (_config != config) {
        return shared;
    }
    std::pair<std::map<std::string, DisplayProcessorPtr>::iterator, bool> inserted = _displayCache.insert(std::make_pair(key, shared));

    return inserted.first->second;
}

void
ProjectColorManagement::DisplayProcessor::applyForEightBitOutput(float* rgba,
                                                                 int width) const
{
    if (!cpu || (width <= 0)) {
        return;
    }
    const boost_adaptbx::floating_point::FpTrapGuard fpGuard;
    std::call_once(_eightBitLutOnce, [this]() {
        if (eightBitLutAllowed) {
            _eightBitLut = EightBitDisplayLut::bake(cpu);
        }
    });
    if (_eightBitLut) {
        _eightBitLut->apply(*cpu, rgba, width);

        return;
    }
    OCIO::PackedImageDesc desc(rgba, width, 1, 4);
    cpu->apply(desc);
}

OCIO::ConstCPUProcessorRcPtr
ProjectColorManagement::getConversionProcessor(const std::string& src,
                                               const std::string& dst,
                                               const std::vector<std::pair<std::string, std::string>>& context) const
{
    // The unit separator cannot appear in a colourspace name or a variable a user types.
    std::string key = src + "|" + dst;
    for (std::size_t i = 0; i < context.size(); ++i) {
        key += '\x1f' + context[i].first + '\x1f' + context[i].second;
    }
    OCIO::ConstConfigRcPtr config;
    {
        QMutexLocker k(&_mutex);
        std::map<std::string, OCIO::ConstCPUProcessorRcPtr>::const_iterator it = _conversionCache.find(key);
        if (it != _conversionCache.end()) {
            return it->second;
        }
        config = _config;
    }
    if (!config) {
        return OCIO::ConstCPUProcessorRcPtr();
    }

    OCIO::ConstCPUProcessorRcPtr cpu;
    try {
        const boost_adaptbx::floating_point::FpTrapGuard fpGuard;
        OCIO::ConstProcessorRcPtr processor;
        if (context.empty()) {
            processor = config->getProcessor(src.c_str(), dst.c_str());
        } else {
            OCIO::ContextRcPtr editable = config->getCurrentContext()->createEditableCopy();
            for (std::size_t i = 0; i < context.size(); ++i) {
                editable->setStringVar(context[i].first.c_str(), context[i].second.c_str());
            }
            processor = config->getProcessor(editable, src.c_str(), dst.c_str());
        }
        cpu = processor->getOptimizedCPUProcessor(OCIO::BIT_DEPTH_F32, OCIO::BIT_DEPTH_F32, OCIO::OPTIMIZATION_DEFAULT);
    } catch (const std::exception&) {
        return OCIO::ConstCPUProcessorRcPtr();
    }

    QMutexLocker k(&_mutex);
    if (_config == config) {
        _conversionCache[key] = cpu;
    }

    return cpu;
}

ProjectColorManagement::TransformProcessorPtr
ProjectColorManagement::getTransformProcessor(const OCIO::ConstTransformRcPtr& transform,
                                              const std::vector<std::pair<std::string, std::string>>& context,
                                              std::string* error) const
{
    if (!transform) {
        if (error) {
            *error = "No OpenColorIO transform";
        }

        return TransformProcessorPtr();
    }
    // Values print at full precision, so that transforms that differ in any digit differ here.
    std::ostringstream description;
    description.precision(std::numeric_limits<double>::max_digits10);
    description << *transform;
    // The unit separator cannot appear in a variable a user types.
    std::string key = description.str();
    for (std::size_t i = 0; i < context.size(); ++i) {
        key += '\x1f' + context[i].first + '\x1f' + context[i].second;
    }
    OCIO::ConstConfigRcPtr config;
    {
        QMutexLocker k(&_mutex);
        std::unordered_map<std::string, TransformLru::iterator>::const_iterator it = _transformCache.find(key);
        if (it != _transformCache.end()) {
            _transformLru.splice(_transformLru.begin(), _transformLru, it->second);

            return it->second->second;
        }
        config = _config;
    }
    if (!config) {
        if (error) {
            *error = "No OpenColorIO config is loaded";
        }

        return TransformProcessorPtr();
    }

    std::shared_ptr<TransformProcessor> result = std::make_shared<TransformProcessor>();
    try {
        const boost_adaptbx::floating_point::FpTrapGuard fpGuard;
        OCIO::ContextRcPtr editable = config->getCurrentContext()->createEditableCopy();
        for (std::size_t i = 0; i < context.size(); ++i) {
            editable->setStringVar(context[i].first.c_str(), context[i].second.c_str());
        }
        result->processor = config->getProcessor(editable, transform, OCIO::TRANSFORM_DIR_FORWARD);
        result->cpu = result->processor->getOptimizedCPUProcessor(OCIO::BIT_DEPTH_F32, OCIO::BIT_DEPTH_F32, OCIO::OPTIMIZATION_DEFAULT);
    } catch (const std::exception& e) {
        if (error) {
            *error = e.what();
        }

        return TransformProcessorPtr();
    }

    TransformProcessorPtr shared = result;
    QMutexLocker k(&_mutex);
    if (_config != config) {
        return shared;
    }
    // Another thread may have built the same processor meanwhile; every caller then shares the cached one.
    std::unordered_map<std::string, TransformLru::iterator>::const_iterator it = _transformCache.find(key);
    if (it != _transformCache.end()) {
        _transformLru.splice(_transformLru.begin(), _transformLru, it->second);

        return it->second->second;
    }
    _transformLru.push_front(std::make_pair(key, shared));
    _transformCache[key] = _transformLru.begin();
    while (_transformLru.size() > kTransformCacheCapacity) {
        _transformCache.erase(_transformLru.back().first);
        _transformLru.pop_back();
    }

    return shared;
}

std::size_t
ProjectColorManagement::getTransformCacheSize() const
{
    QMutexLocker k(&_mutex);

    return _transformLru.size();
}

void
ProjectColorManagement::reloadFile(const std::string& path)
{
    // The file caches are process-wide; the config keeps processors it built apart from them.
    OCIO::ClearAllCaches();
    QMutexLocker k(&_mutex);
    if (_config) {
        // The config is built here and only shared as const; its processor cache is not part of
        // what the const interface promises.
        std::const_pointer_cast<OCIO::Config>(_config)->clearProcessorCache();
    }
    // A FileTransform describes itself with its source path.
    for (TransformLru::iterator it = _transformLru.begin(); it != _transformLru.end();) {
        if (path.empty() || (it->first.find(path) != std::string::npos)) {
            _transformCache.erase(it->first);
            it = _transformLru.erase(it);
        } else {
            ++it;
        }
    }
}

void
ProjectColorManagement::setWorkingSpace(const std::string& name)
{
    {
        QMutexLocker k(&_mutex);
        _workingSpace = name;
    }
    rebuildPickingProcessors();
    rebuildWorkingColorimetry();
}

bool
ProjectColorManagement::getWorkingToXYZ(double m[9]) const
{
    QMutexLocker k(&_mutex);
    if (_workingToXYZValid) {
        for (int i = 0; i < 9; ++i) {
            m[i] = _workingToXYZMatrix[i];
        }
    }

    return _workingToXYZValid;
}

void
ProjectColorManagement::getWorkingLuma(double w[3]) const
{
    QMutexLocker k(&_mutex);
    for (int i = 0; i < 3; ++i) {
        w[i] = _workingLuma[i];
    }
}

void
ProjectColorManagement::rebuildWorkingColorimetry()
{
    OCIO::ConstConfigRcPtr config;
    std::string working;
    {
        QMutexLocker k(&_mutex);
        config = _config;
        working = _workingSpace;
    }

    bool matrixValid = false;
    double matrix[9] = { 0. };
    double luma[3] = { kRec709Luma[0], kRec709Luma[1], kRec709Luma[2] };

    if (config && !working.empty()) {
        const std::string xyz = resolveRoleOrName(kCieXyzD65InterchangeRole);
        OCIO::ConstCPUProcessorRcPtr cpu = xyz.empty() ? OCIO::ConstCPUProcessorRcPtr() : getConversionProcessor(working, xyz);
        if (cpu) {
            const boost_adaptbx::floating_point::FpTrapGuard fpGuard;
            try {
                // The columns of the working-to-XYZ matrix: the probe's unit vectors are the
                // working space's basis, so each probed XYZ is the matrix column for that basis
                // vector, provided the transform turns out to be linear (checked below).
                float columns[3][3] = {
                    { 1.f, 0.f, 0.f },
                    { 0.f, 1.f, 0.f },
                    { 0.f, 0.f, 1.f }
                };
                for (int c = 0; c < 3; ++c) {
                    cpu->applyRGB(columns[c]);
                }

                const double tolerance = 1e-5;
                bool linear = true;
                // A pure matrix transform (no curve, no offset) satisfies both homogeneity and
                // additivity; a log or other nonlinear working space fails one of them well
                // outside this tolerance, so either check alone is enough to catch it.
                for (int c = 0; c < 3 && linear; ++c) {
                    float doubled[3] = { (c == 0) ? 2.f : 0.f, (c == 1) ? 2.f : 0.f, (c == 2) ? 2.f : 0.f };
                    cpu->applyRGB(doubled);
                    for (int r = 0; r < 3; ++r) {
                        if (std::fabs(doubled[r] - 2. * columns[c][r]) > tolerance) {
                            linear = false;
                            break;
                        }
                    }
                }
                static const int kPairs[3][2] = { { 0, 1 }, { 0, 2 }, { 1, 2 } };
                for (int p = 0; p < 3 && linear; ++p) {
                    const int a = kPairs[p][0];
                    const int b = kPairs[p][1];
                    float sum[3] = { 0.f, 0.f, 0.f };
                    sum[a] += 1.f;
                    sum[b] += 1.f;
                    cpu->applyRGB(sum);
                    for (int r = 0; r < 3; ++r) {
                        if (std::fabs(sum[r] - (columns[a][r] + columns[b][r])) > tolerance) {
                            linear = false;
                            break;
                        }
                    }
                }

                if (linear) {
                    matrixValid = true;
                    for (int c = 0; c < 3; ++c) {
                        matrix[0 * 3 + c] = columns[c][0];
                        matrix[1 * 3 + c] = columns[c][1];
                        matrix[2 * 3 + c] = columns[c][2];
                    }
                }
            } catch (const std::exception&) {
                matrixValid = false;
            }
        }

        if (matrixValid) {
            luma[0] = matrix[3];
            luma[1] = matrix[4];
            luma[2] = matrix[5];
        } else {
            double coefs[3] = { 0., 0., 0. };
            try {
                config->getDefaultLumaCoefs(coefs);
            } catch (const std::exception&) {
                coefs[0] = coefs[1] = coefs[2] = 0.;
            }
            const double sum = coefs[0] + coefs[1] + coefs[2];
            if (sum > 1e-8) {
                luma[0] = coefs[0];
                luma[1] = coefs[1];
                luma[2] = coefs[2];
            }
        }
    }

    const double lumaSum = luma[0] + luma[1] + luma[2];
    if (lumaSum > 1e-8) {
        for (int i = 0; i < 3; ++i) {
            luma[i] /= lumaSum;
        }
    }

    QMutexLocker k(&_mutex);
    if ((_config == config) && (_workingSpace == working)) {
        _workingToXYZValid = matrixValid;
        for (int i = 0; i < 9; ++i) {
            _workingToXYZMatrix[i] = matrix[i];
        }
        for (int i = 0; i < 3; ++i) {
            _workingLuma[i] = luma[i];
        }
    }
}

void
ProjectColorManagement::rebuildPickingProcessors()
{
    OCIO::ConstConfigRcPtr config;
    std::string working;
    {
        QMutexLocker k(&_mutex);
        config = _config;
        working = _workingSpace;
    }

    OCIO::ConstCPUProcessorRcPtr forward, backward;
    if (config && !working.empty()) {
        try {
            const boost_adaptbx::floating_point::FpTrapGuard fpGuard;
            forward = config->getProcessor(working.c_str(), kColorPickingRole)->getDefaultCPUProcessor();
            backward = config->getProcessor(kColorPickingRole, working.c_str())->getDefaultCPUProcessor();
        } catch (const std::exception&) {
            forward.reset();
            backward.reset();
        }
    }

    QMutexLocker k(&_mutex);
    if ((_config == config) && (_workingSpace == working)) {
        _workingToPicking = forward;
        _pickingToWorking = backward;
    }
}

void
ProjectColorManagement::workingToColorPicking(float* r,
                                              float* g,
                                              float* b) const
{
    OCIO::ConstCPUProcessorRcPtr cpu;
    {
        QMutexLocker k(&_mutex);
        cpu = _workingToPicking;
    }
    if (!cpu) {
        return;
    }
    float rgb[3] = { *r, *g, *b };
    const boost_adaptbx::floating_point::FpTrapGuard fpGuard;
    cpu->applyRGB(rgb);
    *r = rgb[0];
    *g = rgb[1];
    *b = rgb[2];
}

void
ProjectColorManagement::colorPickingToWorking(float* r,
                                              float* g,
                                              float* b) const
{
    OCIO::ConstCPUProcessorRcPtr cpu;
    {
        QMutexLocker k(&_mutex);
        cpu = _pickingToWorking;
    }
    if (!cpu) {
        return;
    }
    float rgb[3] = { *r, *g, *b };
    const boost_adaptbx::floating_point::FpTrapGuard fpGuard;
    cpu->applyRGB(rgb);
    *r = rgb[0];
    *g = rgb[1];
    *b = rgb[2];
}

std::vector<ChoiceOption>
ProjectColorManagement::builtinConfigOptions()
{
    std::vector<ChoiceOption> ret;
    const OCIO::BuiltinConfigRegistry& registry = OCIO::BuiltinConfigRegistry::Get();
    const size_t n = registry.getNumBuiltinConfigs();
    for (size_t i = 0; i < n; ++i) {
        std::string label = fromCString(registry.getBuiltinConfigUIName(i));
        if (registry.isBuiltinConfigRecommended(i)) {
            label += " (recommended)";
        }
        ret.push_back(ChoiceOption(std::string(kURIPrefix) + fromCString(registry.getBuiltinConfigName(i)), label, std::string()));
    }
    ret.push_back(ChoiceOption(kCustomConfigName));

    return ret;
}

int
ProjectColorManagement::addConfigChangedCallback(const ConfigChangedCallback& cb)
{
    QMutexLocker k(&_callbacksMutex);
    const int id = _nextCallbackId++;
    _callbacks[id] = cb;

    return id;
}

void
ProjectColorManagement::removeConfigChangedCallback(int id)
{
    QMutexLocker k(&_callbacksMutex);
    _callbacks.erase(id);
}

void
ProjectColorManagement::notifyConfigChanged()
{
    std::vector<ConfigChangedCallback> callbacks;
    {
        QMutexLocker k(&_callbacksMutex);
        for (std::map<int, ConfigChangedCallback>::const_iterator it = _callbacks.begin(); it != _callbacks.end(); ++it) {
            callbacks.push_back(it->second);
        }
    }
    for (std::size_t i = 0; i < callbacks.size(); ++i) {
        if (callbacks[i]) {
            callbacks[i]();
        }
    }
}

NATRON_NAMESPACE_EXIT
