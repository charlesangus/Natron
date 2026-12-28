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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetProject_h
#define Engine_Nodes_Network_CurveNet_CurveNetProject_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCamera.h"

#define PLUGINID_CURVE_PROJECT "curve_Project"

#define kCurveNetProjectParamFitMode "fitMode"

NATRON_NAMESPACE_ENTER

// The choices of fitMode, in the order of HydraRender::FitModeEnum, which they are passed as.
enum class CurveNetProjectFitMode {
    Fill,
    Horizontal,
    Vertical,
    Expand,
};

/**
 * @brief Projects 3D points through a scene camera onto the project format: each input triple
 * <prefix>_x, <prefix>_y, <prefix>_z becomes <prefix>_x and <prefix>_y in canonical coordinates
 * and <prefix>_depth, the distance in front of the camera. A sample behind the camera holds the
 * nearest value in front of it, with a warning. The other curves pass through.
 **/
class CurveNetProject
    : public CurveNetSourceReader {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetProject(NodePtr node);

    virtual ~CurveNetProject();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /// Covers the project format too, which the projection depends on.
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;

    /**
     * @brief Where world (a row vector) lands through worldToFrame (row-major, for row vectors,
     * as GeoCameraProjection::worldToFrame() gives it), in the canonical coordinates of format.
     * False when it is not in front of the camera.
     **/
    static bool projectPoint(const std::array<double, 16>& worldToFrame,
                             const Format& format,
                             const std::array<double, 3>& world,
                             std::array<double, 2>* canonical);

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetProjectPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetProject_h
