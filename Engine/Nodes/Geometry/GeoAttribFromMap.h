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

#ifndef Engine_Nodes_Geometry_GeoAttribFromMap_h
#define Engine_Nodes_Geometry_GeoAttribFromMap_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoImageSampler.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOATTRIBFROMMAP "GeoAttribFromMap"

#define kGeoAttribFromMapParamGroup "group"
#define kGeoAttribFromMapParamAttributeClass "attributeClass"
#define kGeoAttribFromMapParamMapSource "mapSource"
#define kGeoAttribFromMapParamTextureMap "textureMap"
#define kGeoAttribFromMapParamReload "reload"
#define kGeoAttribFromMapParamUdimFilenameExpansion "UDIMFilenameExpansion"
#define kGeoAttribFromMapParamTextureChannel "textureChannel"
#define kGeoAttribFromMapParamVolumeName "volumeName"
#define kGeoAttribFromMapParamUVAttribute "UVAttribute"
#define kGeoAttribFromMapParamExportAttribute "exportAttribute"
#define kGeoAttribFromMapParamExportType "exportType"
#define kGeoAttribFromMapParamLookup "lookup"
#define kGeoAttribFromMapParamOrthographicAxis "orthographicAxis"
#define kGeoAttribFromMapParamCameraPrim "cameraPrim"
#define kGeoAttribFromMapParamFitMode "fitMode"
#define kGeoAttribFromMapParamOutsideValue "outsideValue"
#define kGeoAttribFromMapParamColorChannel "colorChannel"
#define kGeoAttribFromMapParamColorInfluence "colorInfluence"
#define kGeoAttribFromMapParamVisualize "visualize"
#define kGeoAttribFromMapParamDoRemap "doRemap"
#define kGeoAttribFromMapParamColorScale "colorScale"
#define kGeoAttribFromMapParamContrast "contrast"
#define kGeoAttribFromMapParamContrastRolloff "contrastRolloff"
#define kGeoAttribFromMapParamRemapInfluence "remapInfluence"
#define kGeoAttribFromMapParamFilterType "filterType"
#define kGeoAttribFromMapParamFilterWidth "filterWidth"
#define kGeoAttribFromMapParamWrap "wrap"
#define kGeoAttribFromMapParamBorderColor "borderColor"
#define kGeoAttribFromMapParamVertexUVPromotion "vertexUVPromotion"
#define kGeoAttribFromMapParamInvertU "invertU"
#define kGeoAttribFromMapParamInvertV "invertV"
#define kGeoAttribFromMapParamUVScale "UVScale"
#define kGeoAttribFromMapParamUVRotate "UVRotate"
#define kGeoAttribFromMapParamUVTranslate "UVTranslate"

#define kGeoAttribFromMapInputGeometry 0
#define kGeoAttribFromMapInputImage 1
#define kGeoAttribFromMapInputCamera 2

NATRON_NAMESPACE_ENTER

enum GeoAttribFromMapSourceEnum {
    eGeoAttribFromMapSourceColorAttribute = 0,
    eGeoAttribFromMapSourceFile,
    eGeoAttribFromMapSourceImageInput,
    eGeoAttribFromMapSourceVolume,
};

enum GeoAttribFromMapLookupEnum {
    eGeoAttribFromMapLookupUV = 0,
    eGeoAttribFromMapLookupOrthographic,
    eGeoAttribFromMapLookupCamera,
};

enum GeoAttribFromMapAxisEnum {
    eGeoAttribFromMapAxisX = 0,
    eGeoAttribFromMapAxisY,
    eGeoAttribFromMapAxisZ,
};

enum GeoAttribFromMapExportTypeEnum {
    eGeoAttribFromMapExportFloat = 0,
    eGeoAttribFromMapExportVector,
};

enum GeoAttribFromMapColorChannelEnum {
    eGeoAttribFromMapChannelGreyscale = 0,
    eGeoAttribFromMapChannelRed,
    eGeoAttribFromMapChannelGreen,
    eGeoAttribFromMapChannelBlue,
    eGeoAttribFromMapChannelAlpha,
};

enum GeoAttribFromMapFilterEnum {
    eGeoAttribFromMapFilterPoint = 0,
    eGeoAttribFromMapFilterBox,
    eGeoAttribFromMapFilterBartlett,
    eGeoAttribFromMapFilterGaussian,
    eGeoAttribFromMapFilterCatmullRom,
    eGeoAttribFromMapFilterMitchell,
    eGeoAttribFromMapFilterSinc,
    eGeoAttribFromMapFilterHanning,
    eGeoAttribFromMapFilterBlackman,
};

enum GeoAttribFromMapWrapEnum {
    eGeoAttribFromMapWrapRepeat = 0,
    eGeoAttribFromMapWrapStreak,
    eGeoAttribFromMapWrapDecal,
};

enum GeoAttribFromMapPromotionEnum {
    eGeoAttribFromMapPromotionAverage = 0,
    eGeoAttribFromMapPromotionFirstMatch,
};

/**
 * @brief One image to sample: image's pixels, and for each of red, green, blue and alpha the
 * channel of image holding it, -1 for one it does not hold, which reads 0 (alpha 1).
 **/
struct GeoAttribFromMapTexture {
    GeoImageSampler image;
    std::array<int, 4> channelOf = { 0, 1, 2, 3 };

    /** @brief Width over height, pixel aspect included; 1 for an empty image. */
    double aspect() const;
};

/**
 * @brief The image of a UDIM tile (1001 and up), or of tile 0 without UDIM expansion; null for
 * a tile that has no image, which reads Border Color.
 **/
typedef std::function<const GeoAttribFromMapTexture*(int tile)> GeoAttribFromMapTextureSource;

struct GeoAttribFromMapParams {
    // A group pattern read in attributeClass; empty for every element.
    std::string group;
    // Points or primitives.
    GeoAttribClassEnum attributeClass = eGeoAttribClassPoint;
    GeoAttribFromMapSourceEnum mapSource = eGeoAttribFromMapSourceFile;
    bool udim = false;
    // The VDB primitive sampled by Volume; empty for the first one.
    std::string volumeName;
    std::string uvAttribute = "uv";
    std::string exportAttribute = "Cd";
    GeoAttribFromMapExportTypeEnum exportType = eGeoAttribFromMapExportVector;
    GeoAttribFromMapLookupEnum lookup = eGeoAttribFromMapLookupUV;
    GeoAttribFromMapAxisEnum orthographicAxis = eGeoAttribFromMapAxisZ;
    // World points as row vectors [x y z 1] to the camera's frame, 0 to 1 across it after w.
    std::array<double, 16> cameraWorldToFrame = { 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1. };
    std::array<double, 4> outsideValue = { 0., 0., 0., 0. };
    GeoAttribFromMapColorChannelEnum colorChannel = eGeoAttribFromMapChannelGreyscale;
    std::array<double, 3> colorInfluence = { 0.299, 0.587, 0.114 };
    bool visualize = false;
    bool doRemap = false;
    double colorScale = 1.;
    double contrast = 1.;
    double contrastRolloff = 1.;
    // The Remap Influence curve over 0 to 1; empty for the identity.
    std::function<double(double)> remapInfluence;
    // Polled during the per-element loop; a true return stops the cook with an empty error.
    std::function<bool()> aborted;
    GeoAttribFromMapFilterEnum filterType = eGeoAttribFromMapFilterBox;
    // The filter's width in UV space, as a fraction of the map.
    double filterWidth = 0.001;
    GeoAttribFromMapWrapEnum wrap = eGeoAttribFromMapWrapStreak;
    std::array<double, 4> borderColor = { 0., 0., 0., 0. };
    GeoAttribFromMapPromotionEnum vertexUVPromotion = eGeoAttribFromMapPromotionAverage;
    bool invertU = false;
    bool invertV = false;
    std::array<double, 2> uvScale = { 1., 1. };
    // Degrees, counter-clockwise.
    double uvRotate = 0.;
    std::array<double, 2> uvTranslate = { 0., 0. };
};

/**
 * @brief The colour of texture at (u, v), filtered by filterType over filterWidth of the map (at least one pixel) and
 * wrapped per wrap; a pixel Decal reads outside the image is borderColor.
 **/
std::array<double, 4> geoAttribFromMapSample(const GeoAttribFromMapTexture& texture,
                                             double u,
                                             double v,
                                             const GeoAttribFromMapParams& params);

/**
 * @brief The value a colour becomes: the channel or the Color Influence weighted sum of red,
 * green and blue for Float (in [0]), red, green and blue for Vector, then, with doRemap, each
 * clamped to 0 to 1, given contrast about 0.5 where the rolloff lets it, remapped by
 * Remap Influence (Float only) and multiplied by colorScale.
 **/
std::array<double, 3> geoAttribFromMapValue(const std::array<double, 4>& rgba,
                                            const GeoAttribFromMapParams& params);

/** @brief path with its <UDIM> or %(UDIM)d token replaced by tile; path itself when it has neither. */
std::string geoAttribFromMapExpandUdim(const std::string& path,
                                       int tile);

/** @brief Whether path holds a UDIM token. */
bool geoAttribFromMapHasUdimToken(const std::string& path);

/**
 * @brief Reads the image file at path, the channels of layer ("diffuse" reads diffuse.R and
 * the rest) or, with layer empty, R, G, B and A, else the first channels in order (one or two
 * channels being grey and alpha). Fails, with *errorMessage set, for a file that cannot be read
 * or has no such layer.
 **/
bool geoAttribFromMapReadFile(const std::string& path,
                              const std::string& layer,
                              GeoAttribFromMapTexture* texture,
                              std::string* errorMessage);

/**
 * @brief Writes exportAttribute on the elements of attributeClass the group selects, sampled
 * from the map: Cd of the geometry for Color Attribute, the VDB primitive volumeName of the
 * geometry for Volume, else textures. Each element is looked up at its uv (a point's own,
 * else its vertices' per vertexUVPromotion; a primitive's own, else the mean of its vertices'
 * or points'), by an orthographic projection of the geometry's bounds along orthographicAxis,
 * or through cameraWorldToFrame, where a point behind the camera or off its frame takes
 * outsideValue. The image transform applies to the looked up coordinates. With visualize, Cd
 * holds the written colour too.
 *
 * A UV lookup on geometry with no uvAttribute falls back to Orthographic and sets *warning.
 * Fails, with *errorMessage set, for a malformed group, an empty export attribute name, a text
 * or array export attribute, Color Attribute with no Cd or Volume with no such volume.
 **/
bool geoAttribFromMap(GeoDetailBuilder& detail,
                      const GeoAttribFromMapParams& params,
                      const GeoAttribFromMapTextureSource& textures,
                      std::string* warning,
                      std::string* errorMessage);

/**
 * @brief Samples an image, a file or the Image input, into a point or primitive attribute,
 * looked up by uv, an orthographic projection or a camera.
 **/
class GeoAttribFromMap
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Geometry", .kind = eDataKindGeometry },
        InputSpec { .label = "Image", .kind = eDataKindImage, .optional = true },
        InputSpec { .label = "Camera", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOATTRIBFROMMAP,
        .label = "GeoAttribFromMap",
        .description = "Sample an image into a point or primitive attribute: an image file (with UDIM tiles), the Image "
                       "input, the geometry's Cd or a volume. Points are looked up at their texture coordinates (uv), "
                       "by an orthographic projection, or through a camera on the Camera input, so a mask painted or "
                       "composited in the node graph can drive scatter density or any other attribute.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoAttribFromMap.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoAttribFromMapParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoAttribFromMap(node);
    }

    explicit GeoAttribFromMap(NodePtr node);

    virtual ~GeoAttribFromMap();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    GeoAttribFromMapParams readParams(double time,
                                      ViewIdx view) const;
    bool fetchImage(double time,
                    ViewIdx view,
                    const GeoAttribFromMapParams& params,
                    GeoAttribFromMapTexture* texture,
                    std::string* errorMessage) const;
    std::shared_ptr<const GeoAttribFromMapTexture> loadFile(const std::string& path,
                                                            const std::string& layer,
                                                            std::string* errorMessage) const;
    void updateEnabled();

    GeoGroupKnobs _group;
    KnobChoiceWPtr _attributeClass;
    KnobChoiceWPtr _mapSource;
    KnobFileWPtr _textureMap;
    KnobButtonWPtr _reload;
    KnobBoolWPtr _udim;
    KnobStringWPtr _textureChannel;
    KnobStringWPtr _volumeName;
    KnobStringWPtr _uvAttribute;
    KnobStringWPtr _exportAttribute;
    KnobChoiceWPtr _exportType;
    KnobChoiceWPtr _lookup;
    KnobChoiceWPtr _orthographicAxis;
    KnobStringWPtr _cameraPrim;
    KnobChoiceWPtr _fitMode;
    KnobColorWPtr _outsideValue;
    KnobChoiceWPtr _colorChannel;
    KnobDoubleWPtr _colorInfluence;
    KnobBoolWPtr _visualize;
    KnobBoolWPtr _doRemap;
    KnobDoubleWPtr _colorScale;
    KnobDoubleWPtr _contrast;
    KnobDoubleWPtr _contrastRolloff;
    KnobParametricWPtr _remapInfluence;
    KnobChoiceWPtr _filterType;
    KnobDoubleWPtr _filterWidth;
    KnobChoiceWPtr _wrap;
    KnobColorWPtr _borderColor;
    KnobChoiceWPtr _vertexUVPromotion;
    KnobBoolWPtr _invertU;
    KnobBoolWPtr _invertV;
    KnobDoubleWPtr _uvScale;
    KnobDoubleWPtr _uvRotate;
    KnobDoubleWPtr _uvTranslate;

    struct CachedFile {
        long long stamp = 0;
        std::shared_ptr<const GeoAttribFromMapTexture> texture;
    };
    mutable std::mutex _filesMutex;
    // The files the last render read, by path and layer, kept while they are unchanged on disk.
    mutable std::map<std::string, CachedFile> _files;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoAttribFromMap_h
