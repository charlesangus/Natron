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

#include "USDScatterInstances.h"

#include <climits>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QString>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Format.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kDefaultPrimName = "ScatterInstances";

RepeatedKnobSpec
stringEntry(const char* stem,
            const QString& label,
            const QString& hint,
            const char* defaultValue)
{
    RepeatedKnobSpec s;
    s.type = RepeatedKnobSpec::Type::String;
    s.stem = stem;
    s.label = label.toStdString();
    s.hint = hint.toStdString();
    s.defaultString = defaultValue;
    s.animates = false;

    return s;
}

RepeatedKnobSpec
doubleEntry(const char* stem,
            const QString& label,
            const QString& hint,
            int dimension,
            double defaultValue,
            double displayMinimum,
            double displayMaximum)
{
    RepeatedKnobSpec s;
    s.type = RepeatedKnobSpec::Type::Double;
    s.stem = stem;
    s.label = label.toStdString();
    s.hint = hint.toStdString();
    s.dimension = dimension;
    s.defaults = std::vector<double>((std::size_t)dimension, defaultValue);
    s.displayMinimum = displayMinimum;
    s.displayMaximum = displayMaximum;
    s.animates = false;

    return s;
}

} // anonymous namespace

RepeatedBlockSpec
USDScatterInstances::protoGroupSpec()
{
    RepeatedBlockSpec spec;
    spec.countName = kUSDScatterInstancesParamProtoGroups;
    spec.countLabel = tr("Proto Groups").toStdString();
    spec.countHint = tr("The number of prototype groups. Each instance is given one group, by the Method, then one of "
                        "the group's prototypes at random.")
                         .toStdString();
    spec.countDefault = 1;
    spec.countMinimum = 1;
    spec.countMaximum = 64;
    spec.groupStem = kUSDScatterInstancesProtoGroupStem;
    spec.groupLabel = tr("Proto Group").toStdString();
    spec.groupLabelShowsIndex = true;
    spec.knobNamesCarryGroup = true;
    spec.knobs.push_back(stringEntry(kUSDScatterInstancesProtoGroupEntryPrimPattern, tr("Prim Pattern"),
                                     tr("A path expression naming the group's prototype prims, such as /Trees/* or "
                                        "\"/Props/Rock /Props/Stump\". Blank takes every child of Prototypes Root."),
                                     ""));
    spec.knobs.push_back(doubleEntry(kUSDScatterInstancesProtoGroupEntryWeight, tr("Weight"),
                                     tr("With the Weights method, how likely the group is to be picked, relative to the other "
                                        "groups' weights."),
                                     1, 1., 0., 10.));
    spec.knobs.back().minimum = 0.;

    return spec;
}

RepeatedBlockSpec
USDScatterInstances::randomPrimvarSpec()
{
    RepeatedBlockSpec spec;
    spec.countName = kUSDScatterInstancesParamRandomPrimvars;
    spec.countLabel = tr("Random Primvars").toStdString();
    spec.countHint = tr("The number of primvars given a random value per instance, for shading variation.").toStdString();
    spec.countDefault = 0;
    spec.countMinimum = 0;
    spec.countMaximum = 64;
    spec.groupStem = kUSDScatterInstancesRandomPrimvarStem;
    spec.groupLabel = tr("Random Primvar").toStdString();
    spec.groupLabelShowsIndex = true;
    spec.knobNamesCarryGroup = true;
    spec.knobs.push_back(stringEntry(kUSDScatterInstancesRandomPrimvarEntryName, tr("Name"),
                                     tr("The primvar's name, without the primvars: namespace."), "random"));

    RepeatedKnobSpec type;
    type.type = RepeatedKnobSpec::Type::Choice;
    type.stem = kUSDScatterInstancesRandomPrimvarEntryType;
    type.label = tr("Type").toStdString();
    type.hint = tr("The primvar's value type.").toStdString();
    type.choices = { ChoiceOption("float", tr("Float").toStdString(), tr("A float between the first components of Min and Max.").toStdString()),
                     ChoiceOption("int", tr("Int").toStdString(), tr("An integer from the first component of Min to that of Max, both included.").toStdString()),
                     ChoiceOption("color", tr("Color").toStdString(), tr("A color3f, each component between those of Min and Max.").toStdString()),
                     ChoiceOption("vector", tr("Vector").toStdString(), tr("A vector3f, each component between those of Min and Max.").toStdString()) };
    type.defaults = { 0. };
    type.animates = false;
    spec.knobs.push_back(type);

    spec.knobs.push_back(doubleEntry(kUSDScatterInstancesRandomPrimvarEntryMin, tr("Min"),
                                     tr("The smallest value. Float and Int read the first component."), 3, 0., 0., 1.));
    spec.knobs.push_back(doubleEntry(kUSDScatterInstancesRandomPrimvarEntryMax, tr("Max"),
                                     tr("The largest value. Float and Int read the first component."), 3, 1., 0., 1.));

    return spec;
}

USDScatterInstances::USDScatterInstances(NodePtr node)
    : NativeEffectBase(node)
    , _protoGroups(protoGroupSpec())
    , _randomPrimvars(randomPrimvarSpec())
{
}

USDScatterInstances::~USDScatterInstances()
{
}

const NodeSpec*
USDScatterInstances::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDScatterInstances::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_primPath.lock(), getSceneNodeDefaultPrimPath(this, kDefaultPrimName));
}

void
USDScatterInstances::initializeKnobs()
{
    KnobPagePtr scatterPage = createKnob<KnobPage>(tr("Scatter").toStdString());
    KnobPagePtr masksPage = createKnob<KnobPage>(tr("Masks").toStdString());
    KnobPagePtr transformsPage = createKnob<KnobPage>(tr("Transforms").toStdString());
    KnobPagePtr prototypesPage = createKnob<KnobPage>(tr("Prototypes").toStdString());
    KnobPagePtr shadingPage = createKnob<KnobPage>(tr("Shading").toStdString());

    auto addSeparator = [this](const KnobPagePtr& page,
                               const QString& label) {
        KnobSeparatorPtr separator = createKnob<KnobSeparator>(label.toStdString());
        page->addKnob(separator);
    };
    auto addBool = [this](const KnobPagePtr& page,
                          const char* name,
                          const QString& label,
                          const QString& toolTip,
                          bool defaultValue) {
        KnobBoolPtr knob = createKnob<KnobBool>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    auto addInt = [this](const KnobPagePtr& page,
                         const char* name,
                         const QString& label,
                         const QString& toolTip,
                         int defaultValue,
                         int minimum,
                         int displayMaximum) {
        KnobIntPtr knob = createKnob<KnobInt>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setMinimum(minimum);
        knob->setDisplayMinimum(minimum);
        knob->setDisplayMaximum(displayMaximum);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    auto addDouble = [this](const KnobPagePtr& page,
                            const char* name,
                            const QString& label,
                            const QString& toolTip,
                            double defaultValue,
                            double minimum,
                            double displayMinimum,
                            double displayMaximum) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setMinimum(minimum);
        knob->setDisplayMinimum(displayMinimum);
        knob->setDisplayMaximum(displayMaximum);
        page->addKnob(knob);

        return knob;
    };
    auto addString = [this](const KnobPagePtr& page,
                            const char* name,
                            const QString& label,
                            const QString& toolTip,
                            const char* defaultValue) {
        KnobStringPtr knob = createKnob<KnobString>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    auto addChoice = [this](const KnobPagePtr& page,
                            const char* name,
                            const QString& label,
                            const QString& toolTip,
                            const std::vector<ChoiceOption>& options,
                            int defaultValue) {
        KnobChoicePtr knob = createKnob<KnobChoice>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->populateChoices(options);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    const QString mapHint = tr("Either an image file, or \"Input 2\", \"Input 3\" or \"Input 4\" for the image of the node connected "
                               "to the Density Map, Scale Map or Peak Map input. The map's luminance is read at each point's "
                               "texture coordinates (TexCoord Source).");
    auto addMap = [this, &mapHint](const KnobPagePtr& page,
                                   const char* name,
                                   const QString& label,
                                   const QString& purpose,
                                   const char* defaultValue) {
        KnobFilePtr knob = createKnob<KnobFile>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip((purpose + QLatin1Char(' ') + mapHint).toStdString());
        knob->setFileExtensions({ "exr", "tif", "tiff", "tx", "png", "jpg", "jpeg", "tga", "bmp", "hdr", "dpx", "avif" });
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };

    _primPath = createScenePrimPathKnob(this, scatterPage, getSceneNodeDefaultPrimPath(this, kDefaultPrimName),
                                        tr("The Xform prim the node authors. The point instancer is its pointinstancer child, and "
                                           "the second input's prototypes go under Prototypes Root."));
    addChoice(scatterPage, kUSDScatterInstancesParamExecutionMode, tr("Execution Mode"),
              tr("How the instances are made. The point instancer is authored when the node cooks, so every render "
                 "delegate draws the same instances."),
              { ChoiceOption("authorPointInstancer", tr("Author PointInstancer").toStdString(),
                             tr("Authors positions, orientations, scales and prototype indices on a point instancer.").toStdString()) },
              0);
    addChoice(scatterPage, kUSDScatterInstancesParamUpAxis, tr("Up Axis"),
              tr("The world's up direction, which the prototypes' own up axis is aligned to. Each prototype faces down "
                 "the next axis along: +Z for a Y up, +X for a Z up and +Y for an X up."),
              { ChoiceOption("x", tr("X").toStdString(), ""),
                ChoiceOption("y", tr("Y").toStdString(), ""),
                ChoiceOption("z", tr("Z").toStdString(), "") },
              (int)eUSDScatterInstancesUpAxisY);
    addBool(scatterPage, kUSDScatterInstancesParamEnableCamera, tr("Enable Camera"),
            tr("Uses the camera at Camera Path, for the Camera mask and Camera Projection texture coordinates."), false);
    KnobStringPtr cameraPath = addString(scatterPage, kUSDScatterInstancesParamCameraPath, tr("Camera Path"),
                                         tr("The path of the camera prim in the scene. Empty uses the scene's first camera."), "");
    cameraPath->setPrimPathHint(KnobString::ePrimPathHintPath);

    addSeparator(scatterPage, tr("Source Geometry"));
    _primPattern.create(this, scatterPage, kUSDScatterInstancesParamPrimPattern, tr("Prim Pattern"),
                        tr("The meshes instances are scattered over. Matched prims that are not meshes are left alone."));
    addChoice(scatterPage, kUSDScatterInstancesParamAnimation, tr("Animation"),
              tr("How the instances follow meshes that move."),
              { ChoiceOption("none", tr("None").toStdString(),
                             tr("The meshes are read at the first frame and the instances are not animated.").toStdString()),
                ChoiceOption("rigid", tr("Rigid Transforms").toStdString(),
                             tr("Points are placed on the first frame's meshes and follow them at every frame.").toStdString()),
                ChoiceOption("deforming", tr("Deforming Transforms").toStdString(),
                             tr("Points are placed on the Rest Primvar positions when the meshes have them, so they stay put "
                                "on the surface as it deforms, and follow the meshes at every frame.")
                                 .toStdString()) },
              (int)eUSDScatterInstancesAnimationNone);
    addString(scatterPage, kUSDScatterInstancesParamRestPrimvar, tr("Rest Primvar"),
              tr("With Deforming Transforms, the vertex primvar holding the meshes' rest positions. Meshes without it are "
                 "scattered on their first frame."),
              "rest");
    addChoice(scatterPage, kUSDScatterInstancesParamTexCoordSource, tr("Tex Coord Source"),
              tr("Where the texture maps are looked up."),
              { ChoiceOption("geometry", tr("Geometry").toStdString(),
                             tr("At the meshes' TexCoord Primvar.").toStdString()),
                ChoiceOption("cameraProjection", tr("Camera Projection").toStdString(),
                             tr("Where the camera at Camera Path sees each point in its frame. Needs Enable Camera.").toStdString()) },
              (int)eUSDScatterInstancesTexCoordGeometry);
    addString(scatterPage, kUSDScatterInstancesParamTexCoordPrimvar, tr("Tex Coord Primvar"),
              tr("The meshes' texture coordinate primvar."), "st");

    addSeparator(scatterPage, tr("Scattering"));
    addChoice(scatterPage, kUSDScatterInstancesParamPointCountMethod, tr("Point Count Method"),
              tr("How many points are scattered."),
              { ChoiceOption("number", tr("Number of Instances").toStdString(),
                             tr("A total count, spread over the meshes by area.").toStdString()),
                ChoiceOption("density", tr("Instance Density").toStdString(),
                             tr("A count per unit of area.").toStdString()),
                ChoiceOption("faceCentroids", tr("Face Centroids").toStdString(),
                             tr("One point at the centre of each face.").toStdString()) },
              (int)eUSDScatterInstancesPointCountNumber);
    addInt(scatterPage, kUSDScatterInstancesParamScatterCount, tr("Scatter Count"),
           tr("The number of points scattered, before the masks remove any."), 1000, 0, 100000);
    addBool(scatterPage, kUSDScatterInstancesParamEnableScatterCountMap, tr("Enable Scatter Count Map"),
            tr("Spreads the count by Scatter Count Map, so black areas get no points."), false);
    addMap(scatterPage, kUSDScatterInstancesParamScatterCountMap, tr("Scatter Count Map"),
           tr("The map the count is spread by."), "Input 2");
    addBool(scatterPage, kUSDScatterInstancesParamEnableScatterCountPrimvar, tr("Enable Scatter Count Primvar"),
            tr("Spreads the count by Scatter Count Primvar."), false);
    addString(scatterPage, kUSDScatterInstancesParamScatterCountPrimvar, tr("Scatter Count Primvar"),
              tr("The float or integer mesh primvar the count is spread by."), "density");
    addDouble(scatterPage, kUSDScatterInstancesParamScatterDensity, tr("Scatter Density"),
              tr("The number of points per unit of area, or per unit of texture space with Scatter In Texture Space."),
              1., 0., 0., 100.);
    addBool(scatterPage, kUSDScatterInstancesParamEnableScatterDensityMap, tr("Enable Scatter Density Map"),
            tr("Multiplies the density by Scatter Density Map."), false);
    addMap(scatterPage, kUSDScatterInstancesParamScatterDensityMap, tr("Scatter Density Map"),
           tr("The map the density is multiplied by."), "Input 2");
    addBool(scatterPage, kUSDScatterInstancesParamEnableScatterDensityPrimvar, tr("Enable Scatter Density Primvar"),
            tr("Multiplies the density by Scatter Density Primvar."), false);
    addString(scatterPage, kUSDScatterInstancesParamScatterDensityPrimvar, tr("Scatter Density Primvar"),
              tr("The float or integer mesh primvar the density is multiplied by."), "density");
    addBool(scatterPage, kUSDScatterInstancesParamScatterInTextureSpace, tr("Scatter In Texture Space"),
            tr("Spreads the points evenly over the texture coordinates rather than over the surface."), false);
    addBool(scatterPage, kUSDScatterInstancesParamEnableScatterFacesMap, tr("Enable Scatter Faces Map"),
            tr("Keeps only the faces whose centre reads 0.5 or more in Scatter Faces Map."), false);
    addMap(scatterPage, kUSDScatterInstancesParamScatterFacesMap, tr("Scatter Faces Map"),
           tr("The map that shows or hides each face's instance."), "Input 2");
    addBool(scatterPage, kUSDScatterInstancesParamEnableScatterFacesPrimvar, tr("Enable Scatter Faces Primvar"),
            tr("Keeps only the faces where Scatter Faces Primvar is 0.5 or more."), false);
    addString(scatterPage, kUSDScatterInstancesParamScatterFacesPrimvar, tr("Scatter Faces Primvar"),
              tr("The float or integer mesh primvar that shows or hides each face's instance."), "mask");
    addInt(scatterPage, kUSDScatterInstancesParamMaxPointLimit, tr("Max Point Limit"),
           tr("The most points scattered, whatever the count or density asks for."), 1000000, 0, 10000000);
    addInt(scatterPage, kUSDScatterInstancesParamRelaxIterations, tr("Relax Iterations"),
           tr("How many times the points push each other apart, for an even spread. 0 leaves them where they land."),
           10, 0, 100);
    KnobIntPtr scatterSeed = addInt(scatterPage, kUSDScatterInstancesParamScatterSeed, tr("Scatter Seed"),
                                    tr("Picks a different random spread of points, masks and prototype picks."), 0, 0, 100);
    scatterSeed->setMinimum(INT_MIN);

    addSeparator(masksPage, tr("Up Axis Direction"));
    addBool(masksPage, kUSDScatterInstancesParamUpAxisDirection, tr("Up Axis Direction"),
            tr("Keeps only the points where the surface faces the up axis within Max Angle."), false);
    addDouble(masksPage, kUSDScatterInstancesParamMaxAngle, tr("Max Angle"),
              tr("The largest angle, in degrees, between the surface normal and the up axis."), 45., 0., 0., 180.);
    addBool(masksPage, kUSDScatterInstancesParamReverseDirection, tr("Reverse Direction"),
            tr("Measures the angle against the up axis reversed, for the undersides of surfaces."), false);
    addBool(masksPage, kUSDScatterInstancesParamCastShadows, tr("Cast Shadows"),
            tr("Also removes the points that the scattered meshes cover when seen from along the up axis, as a light "
               "straight above them would shadow them."),
            false);
    addBool(masksPage, kUSDScatterInstancesParamInvertDirection, tr("Invert Direction"),
            tr("Keeps the points this mask would remove instead."), false);

    addSeparator(masksPage, tr("Ambient Occlusion"));
    addBool(masksPage, kUSDScatterInstancesParamAmbientOcclusion, tr("Ambient Occlusion"),
            tr("Masks the points by how much of the sky above the surface the scene's meshes hide."), false);
    addDouble(masksPage, kUSDScatterInstancesParamMaxRayDistance, tr("Max Ray Distance"),
              tr("How far, in world units, the occlusion rays look for surfaces."), 1., 0., 0., 100.);
    addDouble(masksPage, kUSDScatterInstancesParamInputMin, tr("Input Min"),
              tr("The occlusion, from 0 to 1, at or below which the mask is 0."), 0., 0., 0., 1.);
    addDouble(masksPage, kUSDScatterInstancesParamInputMax, tr("Input Max"),
              tr("The occlusion, from 0 to 1, at or above which the mask is 1."), 1., 0., 0., 1.);
    addInt(masksPage, kUSDScatterInstancesParamOcclusionRays, tr("Occlusion Rays"),
           tr("The number of rays cast from each point: more is smoother and slower."), 16, 1, 256);
    addBool(masksPage, kUSDScatterInstancesParamInvertOcclusion, tr("Invert Occlusion"),
            tr("Inverts the mask, keeping open areas rather than occluded ones."), false);

    addSeparator(masksPage, tr("Camera"));
    addBool(masksPage, kUSDScatterInstancesParamEnableCameraMask, tr("Enable Camera Mask"),
            tr("Keeps only the points the camera at Camera Path sees. Needs Enable Camera."), false);
    addDouble(masksPage, kUSDScatterInstancesParamCameraMaskPadding, tr("Camera Mask Padding"),
              tr("Widens the frame by this fraction of its size, half on each side; negative narrows it."), 0., -1., -0.5, 0.5);
    addBool(masksPage, kUSDScatterInstancesParamEnableCameraMaskNear, tr("Enable Camera Mask Near"),
            tr("Also removes the points nearer the camera than Camera Mask Near."), false);
    addDouble(masksPage, kUSDScatterInstancesParamCameraMaskNear, tr("Camera Mask Near"),
              tr("The distance from the camera, in world units, below which points are removed."), 0.1, 0., 0., 100.);
    addBool(masksPage, kUSDScatterInstancesParamEnableCameraMaskFar, tr("Enable Camera Mask Far"),
            tr("Also removes the points farther from the camera than Camera Mask Far."), false);
    addDouble(masksPage, kUSDScatterInstancesParamCameraMaskFar, tr("Camera Mask Far"),
              tr("The distance from the camera, in world units, beyond which points are removed."), 1000., 0., 0., 10000.);
    addBool(masksPage, kUSDScatterInstancesParamInvertCameraMask, tr("Invert Camera Mask"),
            tr("Keeps the points the camera does not see instead."), false);

    addSeparator(masksPage, tr("PointInstancers"));
    addBool(masksPage, kUSDScatterInstancesParamEnablePointsMask, tr("Enable Points Mask"),
            tr("Removes the points near the instances of other point instancers, so scatters can be layered."), false);
    _pointsMaskPrims.create(this, masksPage, kUSDScatterInstancesParamPointsMaskPrims, tr("Points Mask Prims"),
                            tr("The point instancers whose instances clear the points around them."));
    addDouble(masksPage, kUSDScatterInstancesParamPointsMaskRadius, tr("Points Mask Radius"),
              tr("The distance from each instance within which points are removed."), 1., 0., 0., 10.);
    addDouble(masksPage, kUSDScatterInstancesParamPointsMaskFalloff, tr("Points Mask Falloff"),
              tr("A further distance over which fewer and fewer points are removed."), 0., 0., 0., 10.);
    addBool(masksPage, kUSDScatterInstancesParamPointsMaskUseScales, tr("Points Mask Use Scales"),
            tr("Multiplies the radius by each instance's largest scale."), false);
    addBool(masksPage, kUSDScatterInstancesParamInvertPointsMask, tr("Invert Points Mask"),
            tr("Keeps only the points near the instances instead."), false);

    addSeparator(masksPage, tr("Meshes"));
    addBool(masksPage, kUSDScatterInstancesParamEnableObjectsMask, tr("Enable Objects Mask"),
            tr("Removes the points inside or near other meshes."), false);
    _objectsMaskPrims.create(this, masksPage, kUSDScatterInstancesParamObjectsMaskPrims, tr("Objects Mask Prims"),
                             tr("The meshes that clear the points inside and around them."));
    addDouble(masksPage, kUSDScatterInstancesParamObjectsMaskOffset, tr("Objects Mask Offset"),
              tr("The distance from each mesh's surface within which points are removed."), 0., 0., 0., 10.);
    addDouble(masksPage, kUSDScatterInstancesParamObjectsMaskFalloff, tr("Objects Mask Falloff"),
              tr("A further distance over which fewer and fewer points are removed."), 0., 0., 0., 10.);
    addBool(masksPage, kUSDScatterInstancesParamObjectsMaskBoundingBox, tr("Objects Mask Bounding Box"),
            tr("Measures from each mesh's world bounding box rather than its surface, which is faster."), false);
    addBool(masksPage, kUSDScatterInstancesParamInvertObjectsMask, tr("Invert Objects Mask"),
            tr("Keeps only the points inside or near the meshes instead."), false);

    addSeparator(transformsPage, tr("Orient to Surface"));
    addDouble(transformsPage, kUSDScatterInstancesParamSurfaceBlend, tr("Surface Blend"),
              tr("Blends each instance's up axis from the world's up axis, at 0, to the surface normal, at 1."), 0., 0., 0., 1.);
    addDouble(transformsPage, kUSDScatterInstancesParamSurfaceBlendVariation, tr("Surface Blend Variation"),
              tr("How far each instance's blend may randomly stray from Surface Blend, either way."), 0., 0., 0., 1.);
    addDouble(transformsPage, kUSDScatterInstancesParamSpreadAngle, tr("Spread Angle"),
              tr("Tilts each instance's up axis in a random direction, by up to this many degrees."), 0., 0., 0., 90.);

    addSeparator(transformsPage, tr("Spin"));
    addBool(transformsPage, kUSDScatterInstancesParamEnableDirectionPrimvar, tr("Enable Direction Primvar"),
            tr("Faces each instance along Direction Primvar before the spin."), false);
    addString(transformsPage, kUSDScatterInstancesParamDirectionPrimvar, tr("Direction Primvar"),
              tr("The mesh vector primvar giving each instance's facing direction."), "direction");
    addDouble(transformsPage, kUSDScatterInstancesParamSpin, tr("Spin"),
              tr("The rotation, in degrees, of every instance about its up axis."), 0., -360., -180., 180.);
    addDouble(transformsPage, kUSDScatterInstancesParamSpinVariation, tr("Spin Variation"),
              tr("How far, in degrees, each instance's spin may randomly stray from Spin, either way."), 180., 0., 0., 180.);
    addDouble(transformsPage, kUSDScatterInstancesParamSpinIncrements, tr("Spin Increments"),
              tr("Rounds each spin to a multiple of this many degrees; 0 leaves it as it is."), 0., 0., 0., 90.);
    addBool(transformsPage, kUSDScatterInstancesParamEnableSpinMap, tr("Enable Spin Map"),
            tr("Multiplies each instance's spin by Spin Map."), false);
    addMap(transformsPage, kUSDScatterInstancesParamSpinMap, tr("Spin Map"), tr("The map the spin is multiplied by."), "Input 3");

    addSeparator(transformsPage, tr("Scale"));
    addBool(transformsPage, kUSDScatterInstancesParamScaleFromScatter, tr("Scale From Scatter"),
            tr("Multiplies each instance's scale by its spacing from the relaxed scatter, so denser areas get smaller "
               "instances."),
            false);
    addDouble(transformsPage, kUSDScatterInstancesParamScale, tr("Scale"),
              tr("The uniform scale of every instance."), 1., 0., 0., 10.);
    addDouble(transformsPage, kUSDScatterInstancesParamScaleVariation, tr("Scale Variation"),
              tr("How far each instance's scale may randomly stray from Scale, either way, as a fraction of it."), 0., 0., 0., 1.);
    addBool(transformsPage, kUSDScatterInstancesParamEnableScaleMap, tr("Enable Scale Map"),
            tr("Multiplies each instance's scale by Scale Map."), false);
    addMap(transformsPage, kUSDScatterInstancesParamScaleMap, tr("Scale Map"), tr("The map the scale is multiplied by."), "Input 3");

    addSeparator(transformsPage, tr("Position"));
    addDouble(transformsPage, kUSDScatterInstancesParamPeakOffset, tr("Peak Offset"),
              tr("Moves every instance this far along its up axis."), 0., -1000., -1., 1.);
    addDouble(transformsPage, kUSDScatterInstancesParamPeakVariation, tr("Peak Variation"),
              tr("How far each instance's offset may randomly stray from Peak Offset, either way."), 0., 0., 0., 1.);
    addBool(transformsPage, kUSDScatterInstancesParamEnablePeakMap, tr("Enable Peak Map"),
            tr("Multiplies each instance's offset by Peak Map."), false);
    addMap(transformsPage, kUSDScatterInstancesParamPeakMap, tr("Peak Map"), tr("The map the offset is multiplied by."), "Input 4");
    KnobIntPtr alignmentSeed = addInt(transformsPage, kUSDScatterInstancesParamAlignmentSeed, tr("Alignment Seed"),
                                      tr("Picks different random transforms, leaving the points where they are."), 0, 0, 100);
    alignmentSeed->setMinimum(INT_MIN);

    addBool(prototypesPage, kUSDScatterInstancesParamAddPrototypesFromSecondInput, tr("Add Prototypes From Second Input"),
            tr("Copies the Prototypes input's root prims under Prototypes Root, for the groups to pick from."), true);
    addString(prototypesPage, kUSDScatterInstancesParamPrototypesRoot, tr("Prototypes Root"),
              tr("Where the Prototypes input's root prims go. Empty puts them under the point instancer, at "
                 "<Prim Path>/pointinstancer/Prototypes."),
              "");
    addChoice(prototypesPage, kUSDScatterInstancesParamProtoGroupMethod, tr("Proto Group Method"),
              tr("How each instance's prototype group is picked. Within its group, an instance's prototype is picked at "
                 "random."),
              { ChoiceOption("weights", tr("Weights").toStdString(),
                             tr("At random, each group as likely as its Weight.").toStdString()),
                ChoiceOption("textureMaps", tr("Texture Maps").toStdString(),
                             tr("Proto Group Map holds the group's number, from 0, rounded.").toStdString()),
                ChoiceOption("primvars", tr("Primvars").toStdString(),
                             tr("Proto Group Primvar on the meshes holds the group's number, from 0, rounded.").toStdString()) },
              (int)eUSDScatterInstancesProtoGroupWeights);
    addMap(prototypesPage, kUSDScatterInstancesParamProtoGroupMap, tr("Proto Group Map"),
           tr("The map holding each instance's group number."), "Input 2");
    addString(prototypesPage, kUSDScatterInstancesParamProtoGroupPrimvar, tr("Proto Group Primvar"),
              tr("The float or integer mesh primvar holding each instance's group number."), "protogroup");
    _protoGroups.create(this, prototypesPage);

    addBool(shadingPage, kUSDScatterInstancesParamAssignMaterial, tr("Assign Material"),
            tr("Binds the material at Material Path to the point instancer, so the prototypes take it."), false);
    KnobStringPtr materialPath = addString(shadingPage, kUSDScatterInstancesParamMaterialPath, tr("Material Path"),
                                           tr("The path of the material prim."), "");
    materialPath->setPrimPathHint(KnobString::ePrimPathHintPath);
    addChoice(shadingPage, kUSDScatterInstancesParamMaterialPurpose, tr("Material Purpose"),
              tr("The renders the binding is for."),
              { ChoiceOption("all", tr("All Purpose").toStdString(), tr("Every render.").toStdString()),
                ChoiceOption("full", tr("Full").toStdString(), tr("Final renders.").toStdString()),
                ChoiceOption("preview", tr("Preview").toStdString(), tr("Interactive previews.").toStdString()) },
              (int)eUSDScatterInstancesMaterialPurposeAll);
    addChoice(shadingPage, kUSDScatterInstancesParamMaterialStrength, tr("Material Strength"),
              tr("Whether the binding gives way to the prototypes' own materials."),
              { ChoiceOption("weaker", tr("Weaker than Descendants").toStdString(),
                             tr("Prototypes that have a material keep it.").toStdString()),
                ChoiceOption("stronger", tr("Stronger than Descendants").toStdString(),
                             tr("The material replaces the prototypes' own.").toStdString()) },
              (int)eUSDScatterInstancesMaterialStrengthWeaker);
    addSeparator(shadingPage, tr("Random Primvars"));
    _randomPrimvars.create(this, shadingPage);
    KnobIntPtr primvarSeed = addInt(shadingPage, kUSDScatterInstancesParamPrimvarSeed, tr("Primvar Seed"),
                                    tr("Picks different random primvar values, leaving everything else alone."), 0, 0, 100);
    primvarSeed->setMinimum(INT_MIN);

    updateVisibility();
} // USDScatterInstances::initializeKnobs

KnobIPtr
USDScatterInstances::knobNamed(const char* name) const
{
    return getKnobByName(name);
}

bool
USDScatterInstances::boolValue(const char* name) const
{
    const KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(knobNamed(name));

    return knob && knob->getValue();
}

int
USDScatterInstances::intValue(const char* name) const
{
    const KnobIPtr knob = knobNamed(name);
    if (const KnobChoicePtr choice = std::dynamic_pointer_cast<KnobChoice>(knob)) {
        return choice->getValue();
    }
    if (const KnobIntPtr integer = std::dynamic_pointer_cast<KnobInt>(knob)) {
        return integer->getValue();
    }

    return 0;
}

double
USDScatterInstances::doubleValue(const char* name,
                                 double time) const
{
    const KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(knobNamed(name));

    return knob ? knob->getValueAtTime(time) : 0.;
}

std::string
USDScatterInstances::stringValue(const char* name) const
{
    const KnobStringBasePtr knob = std::dynamic_pointer_cast<KnobStringBase>(knobNamed(name));

    return knob ? QString::fromStdString(knob->getValue()).trimmed().toStdString() : std::string();
}

void
USDScatterInstances::updateVisibility()
{
    const auto show = [this](const char* name,
                             bool visible) {
        if (const KnobIPtr knob = knobNamed(name)) {
            knob->setSecret(!visible);
        }
    };
    const int method = intValue(kUSDScatterInstancesParamPointCountMethod);
    const bool number = (method == (int)eUSDScatterInstancesPointCountNumber);
    const bool density = (method == (int)eUSDScatterInstancesPointCountDensity);
    const bool faces = (method == (int)eUSDScatterInstancesPointCountFaceCentroids);
    show(kUSDScatterInstancesParamScatterCount, number);
    show(kUSDScatterInstancesParamEnableScatterCountMap, number);
    show(kUSDScatterInstancesParamScatterCountMap, number);
    show(kUSDScatterInstancesParamEnableScatterCountPrimvar, number);
    show(kUSDScatterInstancesParamScatterCountPrimvar, number);
    show(kUSDScatterInstancesParamScatterDensity, density);
    show(kUSDScatterInstancesParamEnableScatterDensityMap, density);
    show(kUSDScatterInstancesParamScatterDensityMap, density);
    show(kUSDScatterInstancesParamEnableScatterDensityPrimvar, density);
    show(kUSDScatterInstancesParamScatterDensityPrimvar, density);
    show(kUSDScatterInstancesParamScatterInTextureSpace, density);
    show(kUSDScatterInstancesParamEnableScatterFacesMap, faces);
    show(kUSDScatterInstancesParamScatterFacesMap, faces);
    show(kUSDScatterInstancesParamEnableScatterFacesPrimvar, faces);
    show(kUSDScatterInstancesParamScatterFacesPrimvar, faces);
    show(kUSDScatterInstancesParamRelaxIterations, !faces);

    const int protoMethod = intValue(kUSDScatterInstancesParamProtoGroupMethod);
    show(kUSDScatterInstancesParamProtoGroupMap, protoMethod == (int)eUSDScatterInstancesProtoGroupTextureMaps);
    show(kUSDScatterInstancesParamProtoGroupPrimvar, protoMethod == (int)eUSDScatterInstancesProtoGroupPrimvars);
    for (int block = 1; block <= _protoGroups.getBlockCount(); ++block) {
        if (const KnobIPtr weight = _protoGroups.getKnob(block, kUSDScatterInstancesProtoGroupEntryWeight)) {
            weight->setSecret(protoMethod != (int)eUSDScatterInstancesProtoGroupWeights);
        }
    }
    show(kUSDScatterInstancesParamRestPrimvar, intValue(kUSDScatterInstancesParamAnimation) == (int)eUSDScatterInstancesAnimationDeforming);
    show(kUSDScatterInstancesParamTexCoordPrimvar, intValue(kUSDScatterInstancesParamTexCoordSource) == (int)eUSDScatterInstancesTexCoordGeometry);
}

void
USDScatterInstances::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    _protoGroups.onKnobsAboutToBeLoaded(serialization);
    _randomPrimvars.onKnobsAboutToBeLoaded(serialization);
}

void
USDScatterInstances::onKnobsLoaded()
{
    _protoGroups.onKnobsLoaded();
    _randomPrimvars.onKnobsLoaded();
    updateVisibility();
}

bool
USDScatterInstances::knobChanged(KnobI* k,
                                 ValueChangedReasonEnum /*reason*/,
                                 ViewSpec /*view*/,
                                 double /*time*/,
                                 bool /*originatedFromMainThread*/)
{
    if (_protoGroups.onKnobChanged(k)) {
        updateVisibility();

        return true;
    }
    if (_randomPrimvars.onKnobChanged(k)) {
        return true;
    }
    const std::string name = k ? k->getName() : std::string();
    if ((name == kUSDScatterInstancesParamPointCountMethod) || (name == kUSDScatterInstancesParamProtoGroupMethod)
        || (name == kUSDScatterInstancesParamAnimation) || (name == kUSDScatterInstancesParamTexCoordSource)) {
        updateVisibility();

        return true;
    }

    return false;
}

double
USDScatterInstances::getFormatAspect() const
{
    Format format;
    getApp()->getProject()->getProjectDefaultFormat(&format);

    return (format.height() > 0) ? format.width() * format.getPixelAspectRatio() / format.height() : 1.;
}

std::string
USDScatterInstances::getPrototypesRoot() const
{
    const std::string root = stringValue(kUSDScatterInstancesParamPrototypesRoot);
    if (!root.empty()) {
        return root;
    }
    const KnobStringPtr primPath = _primPath.lock();
    std::string base = primPath ? QString::fromStdString(primPath->getValue()).trimmed().toStdString() : std::string();
    while ((base.size() > 1) && (base.back() == '/')) {
        base.pop_back();
    }

    return ((base == "/") ? std::string() : base) + "/pointinstancer/Prototypes";
}

SceneEvaluationContext
USDScatterInstances::getSceneInputContext(int inputNb,
                                          const SceneEvaluationContext& ctx,
                                          double /*time*/,
                                          ViewIdx /*view*/) const
{
    if (inputNb != kUSDScatterInstancesInputPrototypes) {
        return ctx;
    }

    return SceneNodeAuthoring::getMaterialInputContext(ctx, getPrototypesRoot());
}

void
USDScatterInstances::mapSceneInputReach(int inputNb,
                                        double /*time*/,
                                        ViewIdx /*view*/,
                                        const std::vector<std::string>& in,
                                        std::vector<std::string>* out) const
{
    if (inputNb != kUSDScatterInstancesInputPrototypes) {
        *out = in;

        return;
    }
    SceneNodeAuthoring::mapMaterialInputReach(&_graftMemo, getPrototypesRoot(), in, out);
}

NATRON_NAMESPACE_EXIT
