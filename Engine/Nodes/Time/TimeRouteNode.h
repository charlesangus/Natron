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

#ifndef Engine_Nodes_Time_TimeRouteNode_h
#define Engine_Nodes_Time_TimeRouteNode_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include <QString>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The Source input of a time node that routes whatever reaches it: images, deep images,
 * raw data and geometry (VDB volumes included) alike.
 **/
inline constexpr InputSpec kTimeRouteInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindPolymorphic, .time = InputTime::Any },
};

/**
 * @brief The reason a time node called label gives for refusing a USD scene.
 **/
inline std::string
sceneRefusalMessage(const std::string& label)
{
    return EffectInstance::tr("%1 cannot change the time of a USD scene: it takes images, deep images, raw data and geometry.")
        .arg(QString::fromUtf8(label.c_str()))
        .toStdString();
}

/**
 * @brief Whether a time node whose Source is source routes nothing because that Source is a USD scene.
 **/
inline bool
routeRefusesScene(const EffectInstancePtr& source)
{
    return source && source->producesSceneData();
}

/**
 * @brief A time node made of a Route op whose Source and output are polymorphic: the render
 * paths of images, deep images, raw data and geometry each follow route()'s answer, reading the Source at
 * the time it names. A USD scene is refused: the scene path stacks layers without evaluating
 * them, so routing it to another time would hand it on unchanged. Connecting one is refused, an
 * edge that comes to carry one puts the node in error, and evaluating the node as a scene fails.
 * Wiring its output into a scene input is refused too, so a node with no Source never resolves as a scene.
 **/
template <typename OP>
class TimeRouteNode
    : public ImageNode<OP> {
public:
    explicit TimeRouteNode(NodePtr node)
        : ImageNode<OP>(node)
    {
    }

    virtual Route route(double time,
                        ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        // Only the Source is asked: this node's own kind would need a graph walk on every call.
        const EffectInstancePtr source = this->getInput(0);
        if (!source) {
            return Route::black();
        }
        if (routeRefusesScene(source)) {
            return Route::none();
        }

        return ImageNode<OP>::route(time, view);
    }

    virtual bool canRefuseInputKinds() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool inputRefusesDataKind(int /*inputNb*/,
                                      DataKindEnum kind,
                                      std::string* reason) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        if (kind != eDataKindScene) {
            return false;
        }
        if (reason) {
            *reason = sceneRefusal();
        }

        return true;
    }

    virtual StatusEnum renderScene(const EffectInstance::SceneRenderActionArgs& /*args*/,
                                   ScenePayload* /*outputScene*/,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        if (errorMessage) {
            *errorMessage = sceneRefusal();
        }

        return eStatusFailed;
    }

private:
    std::string sceneRefusal() const
    {
        return sceneRefusalMessage(this->getPluginLabel());
    }
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Time_TimeRouteNode_h
