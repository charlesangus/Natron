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

#ifndef NATRON_ENGINE_KNOBEXPORTPREVIEW_H
#define NATRON_ENGINE_KNOBEXPORTPREVIEW_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <QtCore/QCoreApplication>
#include <QtCore/QFuture>

#include "Engine/EngineFwd.h"
#include "Engine/Knob.h"

NATRON_NAMESPACE_ENTER

struct ExportPreviewResult;
typedef std::shared_ptr<const ExportPreviewResult> ExportPreviewResultPtr;

/**
 * @brief A knob with no value, never saved, whose GUI shows what an export node would write: the
 * prims of the files, by node and file. The holder supplies the work through setJobFactory() and
 * calls notifyStale() whenever what it would show may have changed; the GUI decides when to run it,
 * so nothing is computed while no GUI shows the knob.
 **/
class KnobExportPreview
    : public KnobBoolBase {
    Q_DECLARE_TR_FUNCTIONS(KnobExportPreview)

public:
    // Run off the main thread; it returns early, with what it had, once cancel is set.
    typedef std::function<ExportPreviewResultPtr(const std::atomic<bool>& cancel)> Job;
    // Called on the main thread: reads what the job needs from the holder now.
    typedef std::function<Job()> JobFactory;

    static KnobHelper* BuildKnob(KnobHolder* holder,
                                 const std::string& label,
                                 int dimension,
                                 bool declaredByPlugin = true)
    {
        return new KnobExportPreview(holder, label, dimension, declaredByPlugin);
    }

    KnobExportPreview(KnobHolder* holder,
                      const std::string& label,
                      int dimension,
                      bool declaredByPlugin);

    virtual ~KnobExportPreview();

    void setJobFactory(const JobFactory& factory);

    /**
     * @brief Main thread. Runs the holder's job on the global thread pool. Setting *cancel, or
     * quitPreviews(), stops it early; its result then is partial and is to be dropped.
     **/
    QFuture<ExportPreviewResultPtr> startPreview(const std::shared_ptr<std::atomic<bool>>& cancel);

    // Main thread. Cancels every preview still running and, when blocking, waits for them.
    void quitPreviews(bool blocking);

    // Main thread.
    void notifyStale();

    // Main thread. Returns the id removeStaleListener() takes.
    int addStaleListener(const std::function<void()>& listener);
    void removeStaleListener(int id);

    static const std::string& typeNameStatic() WARN_UNUSED_RETURN;

private:
    virtual bool canAnimate() const OVERRIDE FINAL
    {
        return false;
    }

    virtual const std::string& typeName() const OVERRIDE FINAL
    {
        return typeNameStatic();
    }

    virtual bool isContentHashed() const OVERRIDE FINAL
    {
        return false;
    }

    static const std::string _typeNameStr;

    JobFactory _factory;
    std::vector<std::pair<std::shared_ptr<std::atomic<bool>>, QFuture<ExportPreviewResultPtr>>> _running;
    std::map<int, std::function<void()>> _listeners;
    int _nextListener;
};

typedef std::shared_ptr<KnobExportPreview> KnobExportPreviewPtr;
typedef std::weak_ptr<KnobExportPreview> KnobExportPreviewWPtr;

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_KNOBEXPORTPREVIEW_H
