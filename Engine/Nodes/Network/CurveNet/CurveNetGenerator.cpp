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

#include "CurveNetGenerator.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <mutex>
#include <set>
#include <utility>

#include <QThread>
#include <QThreadPool>

#include "Engine/AppManager.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNamePattern.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/PoolParallelFor.h"

NATRON_NAMESPACE_ENTER

namespace CurveNetGenerator {
namespace {
    NetworkAttribute
    baseAttribute(const std::string& name,
                  const std::string& page,
                  NetworkKnobKind kind,
                  const std::string& hint)
    {
        NetworkAttribute attribute;

        attribute.name = name;
        attribute.label = shaderLabelFromScriptName(name);
        attribute.hint = hint;
        attribute.page = page;
        attribute.knob = kind;
        attribute.port.attribute = name;
        attribute.port.page = page;

        return attribute;
    }
} // namespace

NetworkAttribute
numberAttribute(const std::string& name,
                const std::string& page,
                double defaultValue,
                double displayMinimum,
                double displayMaximum,
                const std::string& hint)
{
    NetworkAttribute attribute = baseAttribute(name, page, NetworkKnobKind::Double, hint);

    attribute.defaults = { defaultValue };
    attribute.hasDisplayMinimum = true;
    attribute.displayMinimum = displayMinimum;
    attribute.hasDisplayMaximum = true;
    attribute.displayMaximum = displayMaximum;

    return attribute;
}

NetworkAttribute
choiceAttribute(const std::string& name,
                const std::string& page,
                const std::vector<std::string>& ids,
                int defaultChoice,
                const std::string& hint)
{
    NetworkAttribute attribute = baseAttribute(name, page, NetworkKnobKind::Choice, hint);

    for (const std::string& id : ids) {
        NetworkChoice choice;
        choice.id = id;
        choice.label = shaderLabelFromScriptName(id);
        choice.value = id;
        attribute.choices.push_back(choice);
    }
    attribute.defaultChoice = defaultChoice;

    return attribute;
}

NetworkAttribute
curveNameAttribute(const std::string& name,
                   const std::string& page,
                   const std::string& defaultPattern,
                   const std::string& hint)
{
    NetworkAttribute attribute = baseAttribute(name, page, NetworkKnobKind::String, hint);

    attribute.defaultText = defaultPattern;

    return attribute;
}

NetworkAttribute
inputAttribute(const std::string& name,
               const std::string& page)
{
    NetworkAttribute in;

    in.name = name;
    in.label = shaderLabelFromScriptName(name);
    in.hint = "Optional. Its curves are added to the generated ones that have the same name, and the others pass through.";
    in.page = page;
    in.linkable = true;
    in.portOnly = true;
    in.port.attribute = name;
    in.port.type = kCurveNetPortType;
    in.port.typeClass = PortTypeClass::Curve;
    in.port.page = page;

    return in;
}

OutputPortDescriptor
outputPort(const std::string& name)
{
    OutputPortDescriptor out;

    out.name = name;
    out.type = kCurveNetPortType;
    out.typeClass = PortTypeClass::Curve;

    return out;
}

bool
expandNames(const std::string& pattern,
            std::vector<std::string>* names,
            std::string* error)
{
    std::vector<std::string> expanded;

    if (!expandCurveNames(pattern, &expanded, error)) {
        return false;
    }
    if (expanded.empty()) {
        *error = "The curve name names no curve";

        return false;
    }
    std::set<std::string> seen;
    for (const std::string& name : expanded) {
        if (!seen.insert(name).second) {
            *error = "The curve name gives \"" + name + "\" more than once";

            return false;
        }
    }
    *names = std::move(expanded);

    return true;
}

double
sampleSeconds(const CurveNetCookContext& context,
              std::size_t sampleIndex)
{
    return context.sampleFrame(sampleIndex) / context.fps();
}

namespace {
    bool
    callerIsPoolThread()
    {
        return QThreadPool::globalInstance()->contains(QThread::currentThread());
    }

    // Gives the calling pool thread's slot back to the pool until the end of the scope. The caller
    // only works through the cook's curves and waits for its helpers, which is what the slot is
    // given back for: counting it would leave a one-thread pool cooking on that thread alone.
    class PoolSlotRelease {
    public:
        explicit PoolSlotRelease(bool release)
            : _released(release)
        {
            if (_released) {
                QThreadPool::globalInstance()->releaseThread();
            }
        }

        ~PoolSlotRelease()
        {
            if (_released) {
                QThreadPool::globalInstance()->reserveThread();
            }
        }

        PoolSlotRelease(const PoolSlotRelease&) = delete;
        PoolSlotRelease& operator=(const PoolSlotRelease&) = delete;

    private:
        const bool _released;
    };
} // namespace

int
cookThreadCount(std::size_t curves)
{
    int threads = appPTR ? appPTR->getNCPUsAvailableForEffect() : 1;

    if (callerIsPoolThread()) {
        ++threads;
    }

    return static_cast<int>(std::max<std::size_t>(1, std::min<std::size_t>(curves, static_cast<std::size_t>(std::max(1, threads)))));
}

void
forEachCurve(std::size_t count,
             const std::function<void(std::size_t)>& work)
{
    const int threads = cookThreadCount(count);
    const PoolSlotRelease slot((threads > 1) && callerIsPoolThread());

    parallelForOnGlobalPool(static_cast<int>(count), threads, [&work](int index) {
        work(static_cast<std::size_t>(index));
    });
}

bool
cookCurves(const CurveNetCookContext& context,
           const std::vector<std::string>& names,
           const FillCurve& fill,
           CurveNetSampleSet* out,
           std::string* error)
{
    const std::size_t count = names.size();
    const std::size_t sampleCount = context.sampleCount();
    const CurveNetSampleSetConstPtr input = context.input(0);
    std::vector<std::vector<double>> results(count);
    std::vector<std::string> errors(count);
    std::vector<char> failed(count, 0);
    std::atomic<bool> stop(false);
    std::exception_ptr thrown;
    std::mutex thrownMutex;

    const auto work = [&](std::size_t c) {
        if (stop.load()) {
            return;
        }
        try {
            results[c].assign(sampleCount, 0.);
            if (!fill(c, &results[c], &errors[c])) {
                failed[c] = 1;
                stop.store(true);

                return;
            }
            const CurveNetSampleSet::SampledCurve* matching = input ? input->find(names[c]) : nullptr;
            if (matching) {
                for (std::size_t i = 0; i < sampleCount; ++i) {
                    if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
                        failed[c] = 1;
                        stop.store(true);

                        return;
                    }
                    results[c][i] += matching->sample(context.sampleFrame(i));
                }
            }
        } catch (...) {
            stop.store(true);
            std::lock_guard<std::mutex> lock(thrownMutex);
            if (!thrown) {
                thrown = std::current_exception();
            }
        }
    };

    forEachCurve(count, work);
    if (thrown) {
        std::rethrow_exception(thrown);
    }
    for (std::size_t c = 0; c < count; ++c) {
        if (failed[c]) {
            if (!errors[c].empty()) {
                *error = errors[c];
            }

            return false;
        }
    }
    if (context.isCancelled()) {
        return false;
    }

    for (std::size_t c = 0; c < count; ++c) {
        CurveNetDescription curve = context.describeCurve(names[c]);
        curve.samples = std::move(results[c]);
        if (!out->addCurve(std::move(curve), error)) {
            return false;
        }
    }
    if (!input) {
        return true;
    }
    const std::set<std::string> generated(names.begin(), names.end());
    for (std::size_t c = 0; c < input->curveCount(); ++c) {
        const CurveNetSampleSet::SampledCurve& from = input->curve(c);
        if (generated.count(from.name())) {
            continue;
        }
        CurveNetDescription curve = context.describeCurve(from.name());
        curve.samples.reserve(sampleCount);
        for (std::size_t i = 0; i < sampleCount; ++i) {
            if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
                return false;
            }
            curve.samples.push_back(from.sample(context.sampleFrame(i)));
        }
        if (!out->addCurve(std::move(curve), error)) {
            return false;
        }
    }

    return true;
}
} // namespace CurveNetGenerator

NATRON_NAMESPACE_EXIT
