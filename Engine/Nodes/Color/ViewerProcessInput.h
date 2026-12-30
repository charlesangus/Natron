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

#ifndef Engine_Nodes_Color_ViewerProcessInput_h
#define Engine_Nodes_Color_ViewerProcessInput_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include <QtCore/QMutex>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_VIEWERPROCESSINPUT "ViewerProcessInput"
#define PLUGIN_MAJOR_NATRON_VIEWERPROCESSINPUT 1

NATRON_NAMESPACE_ENTER

/**
 * @brief The image a viewer shows, inside the group the viewer runs as its Viewer Process. It has
 * no input: it outputs the node the render context's viewerProcess.input names, under the same
 * context, multiplied by viewerProcess.gain when the context sets it. Outside a viewer's process
 * render it outputs black and warns.
 **/
class ViewerProcessInput
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ViewerProcessInput(node);
    }

    explicit ViewerProcessInput(NodePtr node);

    static bool isViewerProcessInput(const NodePtr& node) WARN_UNUSED_RETURN;

    /**
     * @brief The node context names as the viewer's input, null when it names none or no node of
     * the project has that full name. *gain is the gain it sets, 1 when it sets none.
     **/
    NodePtr resolveInput(const RenderContextPtr& context, double* gain) const WARN_UNUSED_RETURN;

private:
    virtual LayerKnobSpec getLayerKnobSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return LayerKnobSpec();
    }

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_VIEWERPROCESSINPUT,
        .label = "ViewerProcessInput",
        .description = "The image a viewer shows, inside a group used as a Viewer Process. A viewer "
                       "whose Viewer Process is the group renders the group's output in place of its "
                       "input, with this node outputting that input, after the viewer gain when the "
                       "viewer's Gain Order is Before Process. Only groups containing a "
                       "ViewerProcessInput can be chosen as a Viewer Process. Rendered any other way, "
                       "it outputs black.",
        .grouping = PLUGIN_GROUP_COLOR,
        .majorVersion = PLUGIN_MAJOR_NATRON_VIEWERPROCESSINPUT,
        .minorVersion = 0,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual Route route(double time,
                        ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The whole context, not only the viewerProcess entries: it pulls the input under it, which
    // reads what the viewer's own context sets for it.
    virtual RenderContextReadSet getExtraContextReads() const OVERRIDE FINAL;

    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual ImageMetadata deriveOutputMetadata(double time,
                                               ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getContextNodeRequests(double time,
                                        ViewIdx view,
                                        const RenderContextPtr& context,
                                        const RectD& roi,
                                        std::vector<ContextNodeRequest>* requests) const OVERRIDE FINAL;

    virtual bool supportsTiles() const OVERRIDE FINAL
    {
        return true;
    }

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::optional<OpKind> opKind() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return OpKind::Point;
    }

    // Only at unit gain: the input then crosses to the device as a copy.
    virtual bool canRenderOnGpu(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool getGpuInputLayer(int inputNb,
                                  const ImageLayerDesc& plane,
                                  double time,
                                  ViewIdx view,
                                  ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool readsGpuInput(int inputNb,
                               const ImageLayerDesc& plane,
                               double time,
                               ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderGpu(const GpuRenderArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Shows, or clears when empty, the warning that no viewer process render names an input.
    void refreshInputMessage(const std::string& message);

    QMutex _messageMutex;
    std::string _messagePosted;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Color_ViewerProcessInput_h
