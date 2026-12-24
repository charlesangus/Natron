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

#ifndef Engine_Nodes_Geometry_GeoPin_h
#define Engine_Nodes_Geometry_GeoPin_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoPinSolve.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOPIN "GeoPin"

#define kGeoPinParamMode "mode"
#define kGeoPinParamPrimPath "primPath"
#define kGeoPinParamCameraPath "cameraPath"
#define kGeoPinParamSolveScale "solveScale"
#define kGeoPinParamPins "pins"
#define kGeoPinParamSolveFrame "solveFrame"
#define kGeoPinParamSolveKeyedFrames "solveKeyedFrames"
#define kGeoPinParamClearPins "clearPins"
#define kGeoPinParamRemoveKey "removeKey"
#define kGeoPinParamTranslate "translate"
#define kGeoPinParamRotate "rotate"
#define kGeoPinParamScale "scale"
#define kGeoPinParamUniformScale "uniformScale"
#define kGeoPinParamRotateOrder "rotateOrder"
#define kGeoPinParamPivot "pivot"

#define kGeoPinInputSource 0
#define kGeoPinInputCamera 1
#define kGeoPinInputPlate 2

NATRON_NAMESPACE_ENTER

enum GeoPinModeEnum {
    eGeoPinModeGeometry = 0,
    eGeoPinModeCamera,
};

/**
 * @brief One pin: a point on the surface, named by a dense primitive number and the primitive's
 * parametric uv (see GeoBVH), so it follows the surface as it deforms, and the plate pixel it
 * should land on at each frame it is keyed at, in GeoPinCamera's pixel coordinates.
 **/
struct GeoPinEntry {
    int id = 0;
    GeoIndex primitive = 0;
    std::array<double, 2> uv { 0., 0. };
    std::map<double, std::array<double, 2>> keys;

    /** @brief The pixel keyed at frame, or nullptr when the pin has no key there. */
    const std::array<double, 2>* keyAt(double frame) const;
};

/**
 * @brief Pins a piece of geometry to a plate: pins on its surface are given the plate pixels they
 * should land on through a camera, and a solve keys the translate, rotate and, with Solve Scale,
 * uniform scale that brings them there. The keyed transform applies as GeoTransform's does, about
 * the pivot, to native geometry, or as a transform op appended to the chosen prim of a USD scene.
 *
 * The solve works in the space the transform applies in: world space for native geometry, the
 * prim's space before the appended op for a scene. Scale and pivot are left as they are, with
 * scale applied to the surface before the solved pose.
 **/
class GeoPinNode
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindPolymorphic, .optional = false },
        InputSpec { .label = "Camera", .kind = eDataKindScene, .role = InputRole::Aux, .optional = true },
        InputSpec { .label = "Plate", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOPIN,
        .label = "GeoPin",
        .description = "Align geometry to a plate with pins: pin points of the surface to where they sit in the plate "
                       "seen through the camera, and solve the transform that brings them there, keyed per frame. "
                       "Takes native geometry or a USD scene, where the transform is appended to the chosen prim.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindPolymorphic,
        .inputs = kInputs,
        .primPathKnob = kGeoPinParamPrimPath,
        .mainInput = kGeoPinInputSource,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoPinNode(node);
    }

    explicit GeoPinNode(NodePtr node);
    virtual ~GeoPinNode();

    /** @brief The pin table as the pins knob stores it, and back; decode fails on malformed text. */
    static std::string encodePins(const std::vector<GeoPinEntry>& pins);
    static bool decodePins(const std::string& text,
                           std::vector<GeoPinEntry>* pins,
                           std::string* errorMessage);

    std::vector<GeoPinEntry> getPins() const;
    void setPins(const std::vector<GeoPinEntry>& pins);

    /** @brief The transform knobs at time, as GeoTransform reads its own. */
    GeoTransformParams getTransformParams(double time,
                                          ViewSpec view) const;

    /**
     * @brief The camera a solve at frame uses, through which the solve space (see the class
     * description) projects onto the plate. Fails with *errorMessage set when there is no camera
     * or no surface to pin.
     **/
    bool getSolveCamera(double frame,
                        ViewIdx view,
                        GeoPinCamera* camera,
                        std::string* errorMessage);

    /**
     * @brief The surface pins are anchored on at frame, before the transform, as the pose's local
     * space sees it: scaled by the scale knob about the pivot. A pin whose primitive is not a
     * polygon of it gets no anchor. Fails as getSolveCamera() does.
     **/
    bool getAnchors(double frame,
                    ViewIdx view,
                    const std::vector<GeoPinEntry>& pins,
                    std::vector<std::optional<std::array<double, 3>>>* anchors,
                    std::string* errorMessage);

    /**
     * @brief Solves frame from the pins keyed there and keys the transform at it. Pins whose
     * primitive is gone are dropped from the table; pins behind the camera are left out. Both are
     * reported in *report, which is empty when every pin was used.
     **/
    bool solveFrame(double frame,
                    std::string* report,
                    std::string* errorMessage);

    /** @brief solveFrame() at every frame a pin is keyed at, in order, each starting from the last. */
    bool solveKeyedFrames(std::string* report,
                          std::string* errorMessage);

    void clearPins();

    /** @brief Removes the transform's keys and the pins' keys at frame. */
    void removeKey(double frame);

    /** @brief What the last solve reported, shown as the node's warning until the next one. */
    std::string getSolveReport() const;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool canRefuseInputKinds() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool inputRefusesDataKind(int inputNb,
                                      DataKindEnum kind,
                                      std::string* reason) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    struct Surface;
    bool readSurface(double frame,
                     ViewIdx view,
                     Surface* surface,
                     std::string* errorMessage);
    bool readCamera(double frame,
                    ViewIdx view,
                    const Surface& surface,
                    GeoPinCamera* camera,
                    std::string* errorMessage);
    bool solveFrameNoReport(double frame,
                            std::vector<GeoPinEntry>* pins,
                            std::vector<std::string>* notes,
                            std::string* errorMessage);
    void setSolveReport(const std::string& report);
    void showMessages();
    std::string getOpName() const;

    KnobChoiceWPtr _mode;
    KnobStringWPtr _primPath;
    KnobStringWPtr _cameraPath;
    KnobBoolWPtr _solveScale;
    KnobStringWPtr _pins;
    KnobButtonWPtr _solveFrame;
    KnobButtonWPtr _solveKeyedFrames;
    KnobButtonWPtr _clearPins;
    KnobButtonWPtr _removeKey;
    KnobDoubleWPtr _translate;
    KnobDoubleWPtr _rotate;
    KnobDoubleWPtr _scale;
    KnobDoubleWPtr _uniformScale;
    KnobChoiceWPtr _rotateOrder;
    KnobDoubleWPtr _pivot;

    mutable std::mutex _reportLock;
    std::string _solveReport;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoPin_h
