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

#ifndef Engine_Nodes_Filter_MapInput_h
#define Engine_Nodes_Filter_MapInput_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <memory>
#include <vector>

#include <QtCore/QtGlobal>

#include "Global/EdgeMode.h"

#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Nodes/NodeSpec.h"
#include "Engine/OverlayPointMap.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"

#define kMapInputLabel "Map"
#define kMapInputParamChannel "mapChannel"
#define kMapInputParamInvert "mapInvert"
#define kMapInputParamResponse "mapResponse"
#define kMapInputParamResponseLinear "linear"
#define kMapInputParamResponseSmooth "smooth"
#define kMapInputParamGamma "mapGamma"
#define kMapInputParamSizeAtBlack "sizeAtBlack"

// The largest Size and Size At Black of a variable-size filter. Radii and halos are derived from
// sizes held to it, which keeps their integer conversions and the box radius search finite.
#define kMapInputMaxSize 1000.

NATRON_NAMESPACE_ENTER

class KnobReader;

/**
 * @brief The Map input of a variable-size filter. It is an Aux input, so the host's mask and mix
 * never blend it: the node reads it itself, through MapInput.
 **/
inline constexpr InputSpec kMapInputSpec = {
    .label = kMapInputLabel,
    .role = InputRole::Aux,
    .optional = true,
};

/**
 * @brief The Map knobs at one time and view. remap() turns a raw Map sample into the Map value,
 * in [0,1]: inverted first when invert is set, clamped to [0,1], raised to the power exponent,
 * 1 / Map Gamma, and then shaped by smoothstep when smooth is set. Exponent 1 without smooth
 * leaves the clamped sample as it is. sizeAt() turns a Map value into a size, sizeAtBlack at 0
 * and the node's own size at 1.
 **/
struct MapInputParams {
    bool invert = false;
    bool smooth = false;
    float exponent = 1.f;
    double sizeAtBlack[2] = { 0., 0. };

    float remap(float raw) const WARN_UNUSED_RETURN;

    double sizeAt(float map, int dimension, double sizeAtWhite) const WARN_UNUSED_RETURN;
};

/**
 * @brief The tooltips of the Map knobs that say what the Map value controls: a size on the
 * variable-size filters, the amount of the warp on the warp nodes.
 **/
struct MapKnobHints {
    const char* response = nullptr;
    const char* responseLinear = nullptr;
    const char* responseSmooth = nullptr;
    const char* gamma = nullptr;
};

inline constexpr MapKnobHints kMapSizeKnobHints = {
    .response = QT_TRANSLATE_NOOP("Natron::EffectInstance", "How Map values between 0 and 1, after Map Gamma, become sizes between Size At Black and Size."),
    .responseLinear = QT_TRANSLATE_NOOP("Natron::EffectInstance", "The size follows the Map value in proportion."),
    .responseSmooth = QT_TRANSLATE_NOOP("Natron::EffectInstance", "Smoothstep, 3m^2 - 2m^3: the size eases out of Size At Black and into Size."),
    .gamma = QT_TRANSLATE_NOOP("Natron::EffectInstance", "Raises the Map, clamped to [0,1], to the power 1/gamma, as the Gamma node does: "
                                                         "above 1 the sizes lean towards Size, below 1 towards Size At Black. 0 and 1 "
                                                         "stay put."),
};

inline constexpr MapKnobHints kMapWarpKnobHints = {
    .response = QT_TRANSLATE_NOOP("Natron::EffectInstance", "How Map values between 0 and 1, after Map Gamma, become the amount of the warp, "
                                                            "from none at 0 to all of it at 1."),
    .responseLinear = QT_TRANSLATE_NOOP("Natron::EffectInstance", "The amount follows the Map value in proportion."),
    .responseSmooth = QT_TRANSLATE_NOOP("Natron::EffectInstance", "Smoothstep, 3m^2 - 2m^3: the amount eases out of no warp and into the whole warp."),
    .gamma = QT_TRANSLATE_NOOP("Natron::EffectInstance", "Raises the Map, clamped to [0,1], to the power 1/gamma, as the Gamma node does: "
                                                         "above 1 the amounts lean towards the whole warp, below 1 towards no warp. 0 "
                                                         "and 1 stay put."),
};

struct MapRange {
    float min = 0.f;
    float max = 0.f;
};

/**
 * @brief The Map values of a pixel window. Under EdgeMode::Black a pixel outside the window reads
 * outside(), the value the Map has beyond its image; under EdgeMode::Stretch it reads the nearest
 * pixel of the window, which holds the Map's own edge clamped outwards.
 **/
class MapPlane {
public:
    MapPlane() = default;

    void reset(const RectI& window, float fill, EdgeMode mode = EdgeMode::Black);

    EdgeMode edgeMode() const
    {
        return _edgeMode;
    }

    const RectI& window() const
    {
        return _window;
    }

    float outside() const
    {
        return _outside;
    }

    float at(int x, int y) const WARN_UNUSED_RETURN;

    float* row(int y) WARN_UNUSED_RETURN;

    const float* row(int y) const WARN_UNUSED_RETURN;

    /**
     * @brief The smallest and largest Map value in rect. Under EdgeMode::Black the part of rect
     * outside the window counts as outside(); under EdgeMode::Stretch rect is clamped onto the
     * window. An empty rect, or an empty window, gives outside() for both.
     **/
    MapRange tileRange(const RectI& rect) const WARN_UNUSED_RETURN;

private:
    RectI _window;
    float _outside = 0.f;
    EdgeMode _edgeMode = EdgeMode::Black;
    std::vector<float> _values;
};

namespace OverlayMapFetch {
class MapImage;
}

/**
 * @brief The remapped Map values an overlay reads, resolved once per overlay mapping so that
 * reading one point is a lookup into the small copy of the Map.
 **/
class MapOverlaySampler {
public:
    /**
     * @brief eMapped once the copy is there, or when no copy is needed; ePending while it is
     * fetched, value() then reading 1; eUnmappable when it could not be made.
     **/
    OverlayPointMap::Result status() const
    {
        return _status;
    }

    double value(const Point& p) const WARN_UNUSED_RETURN;

private:
    friend class MapInput;

    OverlayPointMap::Result _status = OverlayPointMap::eMapped;
    MapInputParams _params;
    std::shared_ptr<const OverlayMapFetch::MapImage> _image;
    double _constant = 1.;
    bool _stretchEdges = false;
};

/**
 * @brief m^exponent for m in (0,1) and exponent > 0, from additions, multiplications, one division
 * and exact bit operations in a fixed order, so that the GPU kernels, which repeat them in
 * Engine/Gpu/Kernels/mapremap.slang, compute the same float. Within about 1e-7 of the exact power;
 * a result below 2^-125 is 0.
 **/
float mapGammaPow(float m, float exponent) WARN_UNUSED_RETURN;

/**
 * @brief The Map convention shared by the variable-size filters: an optional Aux input named Map,
 * a channel of any of its layers, invert, a response curve and gamma, and a size at black that
 * pairs with the node's own size, the size at white. A node holds one MapInput, calls
 * createSizeAtBlackKnob() just before adding its size knob and createKnobs() after it from
 * initializeKnobs(), declareLayerKnob() once its node exists, reports getInputLayersRead() for
 * the Map input, bakes the knobs with bake() and reads the Map for its render window with read().
 **/
class MapInput {
public:
    /**
     * @brief Adds Size At Black to page. sizeDimensions is the dimension count of the node's size
     * knob, which it matches. A signed size runs from -kMapInputMaxSize, for a node whose sign
     * picks its operation.
     **/
    void createSizeAtBlackKnob(KnobHolder* holder, const KnobPagePtr& page, int sizeDimensions, bool isSigned = false);

    /**
     * @brief Adds the Map's channel, invert, response and gamma knobs to page, the response and
     * gamma tooltips from hints. With a group, the knobs go in it rather than directly on page.
     **/
    void createKnobs(KnobHolder* holder, const KnobPagePtr& page, const MapKnobHints& hints = kMapSizeKnobHints, const KnobGroupPtr& group = KnobGroupPtr());

    void declareLayerKnob(const NodePtr& node, int inputNb) const;

    MapInputParams bake(const KnobReader& reader) const WARN_UNUSED_RETURN;

    /**
     * @brief The layer and the channel within it the channel knob selects among the Map input's
     * layers, false when the input is disconnected, the knob is None or the layer is absent.
     **/
    bool resolveChannel(EffectInstance* effect,
                        int inputNb,
                        double time,
                        ViewIdx view,
                        ImageLayerDesc* layer,
                        int* channel) const WARN_UNUSED_RETURN;

    bool getInputLayersRead(EffectInstance* effect,
                            int inputNb,
                            double time,
                            ViewIdx view,
                            std::list<ImageLayerDesc>* layers) const WARN_UNUSED_RETURN;

    /**
     * @brief The Map values over window. A disconnected Map reads 1 everywhere, so the node runs
     * at its full size. Outside its image a connected one follows the Map input's own edge mode:
     * under Black it reads a black pixel, remapped and inverted like any other, under Stretch the
     * image's nearest edge pixel. It reads black everywhere when the channel does not resolve.
     * Fails on a Map image that is not float.
     * Runs on the calling thread, which must not be a pool thread: it fetches and locks the image.
     **/
    StatusEnum read(EffectInstance* effect,
                    int inputNb,
                    const MapInputParams& params,
                    double time,
                    ViewIdx view,
                    const RenderScale& scale,
                    const RectI& window,
                    MapPlane* plane) const WARN_UNUSED_RETURN;

    /**
     * @brief The remapped Map values for an overlay, from the small copy of the Map
     * OverlayMapFetch renders off the calling thread: 1 with the Map disconnected, as in read(),
     * and past the Map's image what read() gives under the Map input's edge mode.
     **/
    MapOverlaySampler overlaySampler(const EffectInstancePtr& effect,
                                     int inputNb,
                                     double time,
                                     ViewIdx view) const WARN_UNUSED_RETURN;

    /// A size held to [0, kMapInputMaxSize]; NaN is 0.
    static double clampSize(double size) WARN_UNUSED_RETURN;

    /// A size held to [-kMapInputMaxSize, kMapInputMaxSize]; NaN is 0.
    static double clampSignedSize(double size) WARN_UNUSED_RETURN;

    /**
     * @brief Fills plane over window with channel of a float image, remapped by params. A null
     * image reads params.remap(0), as a black pixel does; a pixel outside its bounds reads that
     * under EdgeMode::Black and the nearest pixel of the image under EdgeMode::Stretch.
     **/
    static void fill(const Image* image,
                     int channel,
                     const MapInputParams& params,
                     const RectI& window,
                     MapPlane* plane,
                     EdgeMode mode = EdgeMode::Black);

private:
    KnobChannelSelectWPtr _channel;
    KnobBoolWPtr _invert;
    KnobChoiceWPtr _response;
    KnobDoubleWPtr _gamma;
    KnobDoubleWPtr _sizeAtBlack;
    int _sizeDimensions = 0;
    bool _signedSize = false;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_MapInput_h
