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

#include "CurveNetResampling.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

class Poll {
public:
    explicit Poll(const std::function<bool()>& cancelled)
        : _cancelled(cancelled)
    {
    }

    bool stop()
    {
        return ((++_count % kCurveNetCookCancelInterval) == 0) && _cancelled && _cancelled();
    }

private:
    const std::function<bool()>& _cancelled;
    std::size_t _count = 0;
};

// The position, in old sample indices, of new sample k of count over n old samples.
double
pointPosition(std::size_t k,
              std::size_t n,
              std::size_t count)
{
    if (count < 2) {
        return 0.;
    }

    return (double)k * (double)(n - 1) / (double)(count - 1);
}

// The old sample index whose cell holds the middle of new ConstantArea sample k.
std::size_t
cellCentre(std::size_t k,
           std::size_t n,
           std::size_t count)
{
    const double centre = ((double)k + 0.5) * (double)n / (double)count - 0.5;

    return std::min(n - 1, (std::size_t)std::max(0., std::floor(centre + 0.5)));
}

std::size_t
nearestIndex(double p,
             std::size_t n)
{
    return std::min(n - 1, (std::size_t)std::max(0., std::floor(p + 0.5)));
}

double
linearAt(const std::vector<double>& x,
         double p)
{
    const std::size_t n = x.size();
    if ((n == 1) || (p <= 0.)) {
        return x[0];
    }
    if (p >= (double)(n - 1)) {
        return x[n - 1];
    }
    const std::size_t i = (std::size_t)p;
    const double t = p - (double)i;
    if (t == 0.) {
        return x[i];
    }

    return x[i] + (x[i + 1] - x[i]) * t;
}

double
cubicAt(const std::vector<double>& x,
        double p)
{
    const std::size_t n = x.size();
    if ((n == 1) || (p <= 0.)) {
        return x[0];
    }
    if (p >= (double)(n - 1)) {
        return x[n - 1];
    }
    const std::size_t i = (std::size_t)p;
    const double t = p - (double)i;
    if (t == 0.) {
        return x[i];
    }
    const double p1 = x[i];
    const double p2 = x[i + 1];
    const double p0 = (i > 0) ? x[i - 1] : 2. * p1 - p2;
    const double p3 = (i + 2 < n) ? x[i + 2] : 2. * p2 - p1;

    return 0.5 * (2. * p1 + (p2 - p0) * t + (2. * p0 - 5. * p1 + 4. * p2 - p3) * t * t + (3. * (p1 - p2) + p3 - p0) * t * t * t);
}

// The mean of the line through x over [a, b], 0 <= a < b <= n - 1, n at least 2.
bool
linearMean(const std::vector<double>& x,
           double a,
           double b,
           Poll* poll,
           double* mean)
{
    const std::size_t n = x.size();
    double sum = 0.;

    for (std::size_t i = std::min((std::size_t)a, n - 2); (i + 1 < n) && ((double)i < b); ++i) {
        if (poll->stop()) {
            return false;
        }
        const double u = std::max(a, (double)i);
        const double v = std::min(b, (double)(i + 1));
        if (v > u) {
            sum += (v - u) * (x[i] + (x[i + 1] - x[i]) * ((u + v) * 0.5 - (double)i));
        }
    }
    *mean = sum / (b - a);

    return true;
}

bool
resampleLinear(const std::vector<double>& x,
               Poll* poll,
               std::vector<double>* y)
{
    const std::size_t n = x.size();
    const std::size_t count = y->size();
    const double spacing = (count > 1) ? (double)(n - 1) / (double)(count - 1) : (double)(n - 1);

    for (std::size_t k = 0; k < count; ++k) {
        if (poll->stop()) {
            return false;
        }
        const double p = pointPosition(k, n, count);
        if ((spacing <= 1.) || (n < 2)) {
            (*y)[k] = linearAt(x, p);
            continue;
        }
        const double a = std::max(0., p - 0.5 * spacing);
        const double b = std::min((double)(n - 1), p + 0.5 * spacing);
        if (!linearMean(x, a, b, poll, &(*y)[k])) {
            return false;
        }
    }

    return true;
}

bool
resamplePulsePreserve(const std::vector<double>& x,
                      Poll* poll,
                      std::vector<double>* y)
{
    const std::size_t n = x.size();
    const std::size_t count = y->size();
    std::vector<double> rest = x;
    std::vector<std::size_t> pulses;

    for (std::size_t i = 0; i < n; ++i) {
        if (poll->stop()) {
            return false;
        }
        const bool quietBefore = (i == 0) || (x[i - 1] == 0.);
        const bool quietAfter = (i + 1 == n) || (x[i + 1] == 0.);
        if ((x[i] != 0.) && quietBefore && quietAfter) {
            pulses.push_back(i);
            rest[i] = 0.;
        }
    }
    if (!resampleLinear(rest, poll, y)) {
        return false;
    }
    std::vector<bool> placed(count, false);
    for (std::size_t i : pulses) {
        const std::size_t k = (n > 1) ? nearestIndex((double)i * (double)(count - 1) / (double)(n - 1), count) : 0;
        if (!placed[k] || (std::abs(x[i]) > std::abs((*y)[k]))) {
            (*y)[k] = x[i];
            placed[k] = true;
        }
    }

    return true;
}

bool
resampleConstantArea(const std::vector<double>& x,
                     Poll* poll,
                     std::vector<double>* y)
{
    const std::size_t n = x.size();
    const std::size_t count = y->size();
    std::size_t j = 0;

    // Cells are shifted by half a step so old cell j is [j, j + 1]; computing each edge from k
    // alone makes neighbouring new cells share their edge exactly, so no old cell is lost.
    for (std::size_t k = 0; k < count; ++k) {
        const double lo = (double)k * (double)n / (double)count;
        const double hi = (k + 1 == count) ? (double)n : (double)(k + 1) * (double)n / (double)count;
        double sum = 0.;
        while (j < n) {
            if (poll->stop()) {
                return false;
            }
            const double cellHi = (double)(j + 1);
            const double overlap = std::min(hi, cellHi) - std::max(lo, (double)j);
            if (overlap > 0.) {
                sum += x[j] * overlap;
            }
            if (cellHi > hi) {
                break;
            }
            ++j;
        }
        (*y)[k] = sum;
    }

    return true;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

namespace CurveNetResampling {
NetworkAttribute
methodAttribute(const std::string& page)
{
    return CurveNetGenerator::choiceAttribute(kCurveNetResamplingParamMethod, page,
                                              { "noInterpolation", "linear", "cubic", "pulsePreserve", "constantArea" },
                                              (int)CurveNetResampleMethod::Linear,
                                              "How the new samples are made from the old ones: the nearest old sample; a "
                                              "straight line between the old samples, averaging them where there are fewer "
                                              "new samples than old; a smooth cubic through them, which can overshoot; Linear "
                                              "that keeps single-sample pulses at their height and one sample wide; or the "
                                              "old samples each new one covers, summed so that the samples keep their sum.");
}

CurveNetResampleMethod
methodFromChoice(double index)
{
    return (CurveNetResampleMethod)std::clamp((int)index, 0, (int)CurveNetResampleMethod::ConstantArea);
}

bool
resample(const std::vector<double>& x,
         std::size_t count,
         CurveNetResampleMethod method,
         double cycleLength,
         const std::function<bool()>& cancelled,
         std::vector<double>* y)
{
    y->clear();
    const std::size_t n = x.size();
    if ((n == 0) || (count == 0)) {
        return true;
    }
    if (count == n) {
        *y = x;

        return !(cancelled && cancelled());
    }

    Poll poll(cancelled);
    const bool wrap = (cycleLength > 0.) && std::isfinite(cycleLength);
    std::vector<double> cycles, unwrapped;
    if (wrap) {
        cycles.assign(n, 0.);
        unwrapped = x;
        for (std::size_t i = 1; i < n; ++i) {
            if (poll.stop()) {
                return false;
            }
            cycles[i] = cycles[i - 1] - std::round((x[i] - x[i - 1]) / cycleLength);
            unwrapped[i] = x[i] + cycles[i] * cycleLength;
        }
    }
    const std::vector<double>& u = wrap ? unwrapped : x;

    y->assign(count, 0.);
    bool done = true;
    switch (method) {
    case CurveNetResampleMethod::NoInterpolation:
    case CurveNetResampleMethod::Cubic:
        for (std::size_t k = 0; k < count; ++k) {
            if (poll.stop()) {
                return false;
            }
            const double p = pointPosition(k, n, count);
            (*y)[k] = (method == CurveNetResampleMethod::Cubic) ? cubicAt(u, p) : u[nearestIndex(p, n)];
        }
        break;
    case CurveNetResampleMethod::Linear:
        done = resampleLinear(u, &poll, y);
        break;
    case CurveNetResampleMethod::PulsePreserve:
        done = resamplePulsePreserve(u, &poll, y);
        break;
    case CurveNetResampleMethod::ConstantArea:
        done = resampleConstantArea(u, &poll, y);
        break;
    }
    if (!done) {
        return false;
    }

    if (wrap) {
        const bool area = (method == CurveNetResampleMethod::ConstantArea);
        // A ConstantArea sample sums n / count old steps, so the cycles it sheds scale with them.
        const double perSample = area ? cycleLength * (double)n / (double)count : cycleLength;
        for (std::size_t k = 0; k < count; ++k) {
            const std::size_t j = area ? cellCentre(k, n, count) : nearestIndex(pointPosition(k, n, count), n);
            (*y)[k] -= cycles[j] * perSample;
        }
    }

    return !(cancelled && cancelled());
}
} // namespace CurveNetResampling

NATRON_NAMESPACE_EXIT
