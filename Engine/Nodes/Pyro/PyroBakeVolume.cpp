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

#include "PyroBakeVolume.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <exception>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include <QString>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/Nodes/Image/CurveSnapshot.h"
#include "Engine/Nodes/Pyro/PyroQuickSetups.h"

NATRON_NAMESPACE_ENTER

using namespace GeoAttribOps;

namespace {

enum InitializeEnum {
    eInitializeCustom = 0,
    eInitializeSmoke,
    eInitializeFire,
    eInitializeBlackbodyFire,
};

// "scatterTemperatureAt0" -> "Scatter Temperature At 0".
std::string
labelOf(const std::string& name)
{
    std::string label;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const unsigned char c = (unsigned char)name[i];
        if (label.empty()) {
            label += (char)std::toupper(c);
            continue;
        }
        const unsigned char prev = (unsigned char)name[i - 1];
        if (std::isupper(c) || (std::isdigit(c) && !std::isdigit(prev))) {
            label += ' ';
        }
        label += (char)c;
    }

    return label;
}

QString
qLabelOf(const std::string& name)
{
    return QString::fromStdString(labelOf(name));
}

// "fire" + "IntensityScale" -> "fireIntensityScale".
std::string
joined(const char* prefix,
       const char* stem)
{
    return std::string(prefix) + stem;
}

// "enable" + "fire" -> "enableFire".
std::string
capitalised(const char* head,
            const char* prefix,
            const char* tail = "")
{
    std::string p(prefix);
    if (!p.empty()) {
        p[0] = (char)std::toupper((unsigned char)p[0]);
    }

    return std::string(head) + p + tail;
}

ChoiceOption
option(const char* id,
       const QString& label,
       const QString& hint)
{
    return ChoiceOption(id, label.toStdString(), hint.toStdString());
}

std::vector<ChoiceOption>
colorModeOptions()
{
    std::vector<ChoiceOption> o;
    o.push_back(option("ramp", QObject::tr("Ramp"), QObject::tr("The colour ramp at the source value mapped from its range.")));
    o.push_back(option("physicalBlackbody", QObject::tr("Physical Blackbody"),
                       QObject::tr("The colour of a blackbody at the temperature the source value maps to, at a brightness "
                                   "of 1, or at its tone-mapped brightness with Enable Tone Mapping on.")));
    o.push_back(option("planckBlackbody", QObject::tr("Planck Blackbody"),
                       QObject::tr("The colour and true relative brightness of a blackbody at the temperature the source "
                                   "value maps to: 1 at 2000 K, rising steeply above.")));

    return o;
}

struct RampStop {
    double position;
    float rgb[3];
};

const RampStop kFireRamp[] = {
    { 0., { 0.f, 0.f, 0.f } },
    { 0.25, { 0.5f, 0.02f, 0.f } },
    { 0.5, { 1.f, 0.2f, 0.01f } },
    { 0.75, { 1.f, 0.55f, 0.1f } },
    { 1., { 1.f, 0.9f, 0.6f } },
};

const RampStop kGreyRamp[] = {
    { 0., { 0.f, 0.f, 0.f } },
    { 1., { 1.f, 1.f, 1.f } },
};

// Paints the ramp's colours behind its curves, across the whole height of the view.
void
installRampPainter(const KnobParametricPtr& ramp)
{
    const KnobParametricWPtr weakRamp = ramp;
    ramp->setBackgroundPainter([weakRamp](const ParametricBackgroundContext& context) {
        ParametricBackground background;
        const KnobParametricPtr knob = weakRamp.lock();
        const double x0 = (std::max)(0., context.xMin);
        const double x1 = (std::min)(1., context.xMax);
        if (!knob || !(x1 > x0)) {
            return background;
        }
        const int kSliceWidthPixels = 2;
        const int kMaxSlices = 512;
        int slices = 1;
        if (context.pixelScaleX > 0.) {
            slices = (int)std::ceil((x1 - x0) / (kSliceWidthPixels * context.pixelScaleX));
        }
        slices = (std::max)(1, (std::min)(slices, kMaxSlices));
        background.quads.resize(slices);
        auto colorAt = [&knob](double position) {
            std::array<float, 3> color;
            for (int c = 0; c < 3; ++c) {
                double value = 0.;
                if (knob->getValue(c, position, &value) != eStatusOK) {
                    value = 0.;
                }
                color[c] = (float)value;
            }
            return color;
        };
        for (int i = 0; i < slices; ++i) {
            const double left = x0 + (x1 - x0) * double(i) / slices;
            const double right = x0 + (x1 - x0) * double(i + 1) / slices;
            const std::array<float, 3> l = colorAt(left);
            const std::array<float, 3> r = colorAt(right);
            ParametricBackgroundQuad& quad = background.quads[i];
            quad.v[0] = ParametricBackgroundVertex(left, context.yMin, l[0], l[1], l[2]);
            quad.v[1] = ParametricBackgroundVertex(right, context.yMin, r[0], r[1], r[2]);
            quad.v[2] = ParametricBackgroundVertex(right, context.yMax, r[0], r[1], r[2]);
            quad.v[3] = ParametricBackgroundVertex(left, context.yMax, l[0], l[1], l[2]);
        }

        return background;
    });
}

KnobParametricPtr
addColorRamp(KnobHolder* holder,
             const GeoOpsKnobParent& parent,
             const std::string& name,
             const QString& toolTip,
             const RampStop* stops,
             int stopCount)
{
    KnobParametricPtr ramp = AppManager::createKnob<KnobParametric>(holder, labelOf(name), 3);
    ramp->setName(name);
    ramp->setHintToolTip(toolTip.toStdString());
    ramp->setDimensionName(0, "red");
    ramp->setDimensionName(1, "green");
    ramp->setDimensionName(2, "blue");
    ramp->setCurveColor(0, 0.711519527404004, 0.164533420851110, 0.164533420851110);
    ramp->setCurveColor(1, 0., 0.546986106552894, 0.);
    ramp->setCurveColor(2, 0.288480472595996, 0.288480472595996, 0.835466579148890);
    ramp->setParametricRange(0., 1.);
    ramp->setDisplayMinimumsAndMaximums(std::vector<double>(3, 0.), std::vector<double>(3, 1.));
    for (int c = 0; c < 3; ++c) {
        for (int s = 0; s < stopCount; ++s) {
            const StatusEnum added = ramp->addControlPoint(eValueChangedReasonPluginEdited, c, stops[s].position, stops[s].rgb[c], eKeyframeTypeLinear);
            Q_UNUSED(added);
        }
    }
    ramp->setDefaultCurvesFromCurves();
    parent.addKnob(ramp);
    installRampPainter(ramp);

    return ramp;
}

KnobParametricPtr
addRamp(KnobHolder* holder,
        const GeoOpsKnobParent& parent,
        const std::string& name,
        const QString& toolTip,
        double at0,
        double at1)
{
    KnobParametricPtr ramp = AppManager::createKnob<KnobParametric>(holder, labelOf(name), 1);
    ramp->setName(name);
    ramp->setHintToolTip(toolTip.toStdString());
    ramp->setParametricRange(0., 1.);
    ramp->setDisplayMinimumsAndMaximums(std::vector<double>(1, 0.), std::vector<double>(1, 1.));
    StatusEnum added = ramp->addControlPoint(eValueChangedReasonPluginEdited, 0, 0., at0, eKeyframeTypeLinear);
    added = ramp->addControlPoint(eValueChangedReasonPluginEdited, 0, 1., at1, eKeyframeTypeLinear);
    Q_UNUSED(added);
    ramp->setDefaultCurvesFromCurves();
    parent.addKnob(ramp);

    return ramp;
}

KnobDoublePtr
addRange(KnobHolder* holder,
         const GeoOpsKnobParent& parent,
         const std::string& name,
         const QString& toolTip,
         const std::array<double, 2>& defaults)
{
    KnobDoublePtr range = AppManager::createKnob<KnobDouble>(holder, labelOf(name), 2);
    range->setName(name);
    range->setHintToolTip(toolTip.toStdString());
    range->setDefaultValue(defaults[0], 0);
    range->setDefaultValue(defaults[1], 1);
    parent.addKnob(range);

    return range;
}

KnobButtonPtr
addComputeButton(KnobHolder* holder,
                 const GeoOpsKnobParent& parent,
                 const std::string& name,
                 const QString& what)
{
    KnobButtonPtr button = AppManager::createKnob<KnobButton>(holder, labelOf(name));
    button->setName(name);
    button->setHashExempt(true);
    button->setHintToolTip(QObject::tr("Sets the range to the smallest and largest value of the volume bound to %1 in the "
                                       "last input rendered. With no input rendered yet, or no such volume, the range is "
                                       "kept.")
                               .arg(what)
                               .toStdString());
    parent.addKnob(button);

    return button;
}

KnobColorPtr
addColor(KnobHolder* holder,
         const GeoOpsKnobParent& parent,
         const std::string& name,
         const QString& toolTip,
         const std::array<double, 3>& defaults)
{
    KnobColorPtr color = AppManager::createKnob<KnobColor>(holder, labelOf(name), 3);
    color->setName(name);
    color->setHintToolTip(toolTip.toStdString());
    for (int d = 0; d < 3; ++d) {
        color->setDefaultValue(defaults[static_cast<std::size_t>(d)], d);
    }
    parent.addKnob(color);

    return color;
}

std::vector<float>
sampledCurve(const KnobParametricWPtr& knob)
{
    std::vector<float> samples;
    if (const KnobParametricPtr ramp = knob.lock()) {
        const CurveSnapshot curve(ramp->getParametricCurve(0));
        samples.resize(kPyroBakeRampSamples);
        for (int i = 0; i < kPyroBakeRampSamples; ++i) {
            samples[static_cast<std::size_t>(i)] = (float)curve.valueAt((double)i / (double)(kPyroBakeRampSamples - 1));
        }
    }

    return samples;
}

std::vector<PyroBakeColor>
sampledColorCurve(const KnobParametricWPtr& knob)
{
    std::vector<PyroBakeColor> samples;
    if (const KnobParametricPtr ramp = knob.lock()) {
        samples.resize(kPyroBakeRampSamples);
        for (int c = 0; c < 3; ++c) {
            const CurveSnapshot curve(ramp->getParametricCurve(c));
            for (int i = 0; i < kPyroBakeRampSamples; ++i) {
                samples[static_cast<std::size_t>(i)][c] = (float)curve.valueAt((double)i / (double)(kPyroBakeRampSamples - 1));
            }
        }
    }

    return samples;
}

std::array<double, 2>
rangeAt(const KnobDoubleWPtr& knob,
        const std::array<double, 2>& fallback,
        double time,
        ViewSpec view)
{
    return { geoKnobValueAt<double>(knob, fallback[0], time, view, 0), geoKnobValueAt<double>(knob, fallback[1], time, view, 1) };
}

std::array<double, 3>
colorAt(const KnobColorWPtr& knob,
        const std::array<double, 3>& fallback,
        double time,
        ViewSpec view)
{
    return { geoKnobValueAt<double>(knob, fallback[0], time, view, 0), geoKnobValueAt<double>(knob, fallback[1], time, view, 1),
             geoKnobValueAt<double>(knob, fallback[2], time, view, 2) };
}

PyroBakeColorModeEnum
colorModeFromIndex(int index)
{
    switch (index) {
    case 1:
        return ePyroBakeColorModePhysicalBlackbody;
    case 2:
        return ePyroBakeColorModePlanckBlackbody;
    default:
        return ePyroBakeColorModeRamp;
    }
}

template <typename T, typename KnobT>
void
setKnob(const std::weak_ptr<KnobT>& knob,
        const T& value)
{
    if (const std::shared_ptr<KnobT> locked = knob.lock()) {
        (void)locked->setValue(value);
    }
}

// A twirl-down group in @p parent, which may itself be a group.
KnobGroupPtr
addGroup(KnobHolder* holder,
         const GeoOpsKnobParent& parent,
         const QString& label,
         const char* name,
         bool open)
{
    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(holder, label);
    group->setName(name);
    group->setDefaultValue(open);
    parent.addKnob(group);

    return group;
}

} // anonymous namespace

std::string
pyroKnobLabel(const std::string& scriptName)
{
    return labelOf(scriptName);
}

void
PyroBakeLookKnobs::ownCreated(KnobHolder* holder,
                              const std::vector<KnobIPtr>& before)
{
    std::unordered_set<const KnobI*> existing;
    for (const KnobIPtr& k : before) {
        existing.insert(k.get());
    }
    for (const KnobIPtr& k : holder->getKnobs_mt_safe()) {
        if (k && !existing.count(k.get())) {
            _owned.insert(k.get());
        }
    }
}

void
PyroBakeLookKnobs::addOwned(const KnobIPtr& knob)
{
    if (knob) {
        _owned.insert(knob.get());
    }
}

bool
PyroBakeLookKnobs::owns(const KnobI* knob) const
{
    return _owned.count(knob) != 0;
}

std::string
PyroBakeLookKnobs::assignMaterialWarning()
{
    return QObject::tr("Assign Material: Material Path is empty, so the baked volumes are output without a material.")
        .toStdString();
}

void
PyroBakeLookKnobs::stampMaterialPath(GeoDetailBuilder& builder,
                                     const std::string& materialPath)
{
    std::vector<GeoOffset> volumes;
    const GeoDetail& detail = builder.detail();
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) == eGeoPrimitiveVDB) {
            volumes.push_back(prim);
        }
    });
    if (volumes.empty()) {
        return;
    }
    GeoAttributeDesc desc;
    desc.name = kPyroBakeMaterialPathAttr;
    desc.storage = eGeoStorageString;
    const GeoAttribute* existing = detail.findAttribute(eGeoAttribClassPrimitive, desc.name);
    if (!existing || !(existing->desc() == desc)) {
        builder.addAttribute(eGeoAttribClassPrimitive, desc);
    }
    GeoAttribute* attribute = builder.attributeForWriting(eGeoAttribClassPrimitive, desc.name);
    if (!attribute) {
        return;
    }
    for (const GeoOffset prim : volumes) {
        attribute->setString(std::size_t(prim), materialPath);
    }
}

void
PyroBakeLookKnobs::createInitialize(KnobHolder* holder,
                                    const GeoOpsKnobParent& parent)
{
    const std::vector<KnobIPtr> before = holder->getKnobs_mt_safe();
    std::vector<ChoiceOption> presets;
    presets.push_back(option("custom", QObject::tr("Custom"), QObject::tr("Leaves every control as it is.")));
    presets.push_back(option("smoke", QObject::tr("Smoke"), QObject::tr("Smoke only: scatter and both fires off.")));
    presets.push_back(option("fire", QObject::tr("Fire"), QObject::tr("Smoke, scatter and fire, all coloured by ramps; second fire off.")));
    presets.push_back(option("blackbodyFire", QObject::tr("Blackbody Fire"),
                             QObject::tr("Smoke, scatter and fire, the scatter and fire coloured as a tone-mapped physical "
                                         "blackbody; second fire off.")));
    _initialize = geoOpsAddChoiceKnob(holder, parent, qLabelOf(kPyroBakeParamInitialize), kPyroBakeParamInitialize,
                                      QObject::tr("Sets the Smoke, Scatter and Fire switches and colour modes to a starting "
                                                  "look. Choosing a preset changes those controls; it does not keep them in "
                                                  "step after."),
                                      presets, eInitializeCustom);
    ownCreated(holder, before);
}

void
PyroBakeLookKnobs::createAssignMaterial(KnobHolder* holder,
                                        const GeoOpsKnobParent& parent)
{
    const std::vector<KnobIPtr> before = holder->getKnobs_mt_safe();
    const KnobBoolPtr assign = geoOpsAddBoolKnob(holder, parent, qLabelOf(kPyroBakeParamAssignMaterial), kPyroBakeParamAssignMaterial,
                                                 QObject::tr("Writes Material Path onto every output volume, so that GeoToUSD binds that "
                                                             "material to it. The material is not created here: it must be a Material "
                                                             "in the scene GeoToUSD writes into. With Material Path empty, the "
                                                             "volumes are output unbound with a warning."),
                                                 false);
    const KnobStringPtr path = geoOpsAddStringKnob(holder, parent, qLabelOf(kPyroBakeParamMaterialPath), kPyroBakeParamMaterialPath,
                                                   QObject::tr("The prim path of the material to bind, such as /materials/fire."),
                                                   std::string());
    _assignMaterial = assign;
    _materialPath = path;
    geoOpsEnableWhen(assign, path);
    ownCreated(holder, before);
}

void
PyroBakeLookKnobs::createMaxVisResolution(KnobHolder* holder,
                                          const GeoOpsKnobParent& parent)
{
    const std::vector<KnobIPtr> before = holder->getKnobs_mt_safe();
    KnobBoolPtr limit = geoOpsAddBoolKnob(holder, parent, qLabelOf(kPyroBakeParamEnableMaxVisResolution),
                                          kPyroBakeParamEnableMaxVisResolution,
                                          QObject::tr("Also outputs a coarser copy of every volume that is larger than Max Vis Resolution "
                                                      "voxels along its longest side, tagged with the proxy purpose, and tags the "
                                                      "full-resolution volumes with the render purpose. The viewer shows the "
                                                      "proxy-purpose copy; renders use the full-resolution render-purpose volume."),
                                          false);
    limit->setAddNewLine(false);
    _enableMaxVisResolution = limit;
    KnobIntPtr maxVis = geoOpsAddIntKnob(holder, parent, qLabelOf(kPyroBakeParamMaxVisResolution), kPyroBakeParamMaxVisResolution,
                                         QObject::tr("The most voxels the proxy-purpose copy of a baked volume has along its "
                                                     "longest side. The render-purpose volume keeps its full resolution."),
                                         256, 8, 4096, 1024);
    geoOpsEnableWhen(limit, maxVis);
    _maxVisResolution = maxVis;
    ownCreated(holder, before);
}

void
PyroBakeLookKnobs::createSmoke(KnobHolder* holder,
                               const GeoOpsKnobParent& parent)
{
    const std::vector<KnobIPtr> before = holder->getKnobs_mt_safe();
    const PyroBakeSmoke defaults;
    _enableSmoke = geoOpsAddBoolKnob(holder, parent, qLabelOf(kPyroBakeParamEnableSmoke), kPyroBakeParamEnableSmoke,
                                     QObject::tr("Writes the smoke volume, scaled by Density Scale, and the smoke colour "
                                                 "volume. Off leaves the input's smoke volumes as they are."),
                                     defaults.enable);
    _densityScale = geoOpsAddDoubleKnob(holder, parent, qLabelOf(kPyroBakeParamDensityScale), kPyroBakeParamDensityScale,
                                        QObject::tr("Multiplies the smoke volume's density."), 1, defaults.densityScale, 0., 10.);
    _smokeColor = addColor(holder, parent, kPyroBakeParamSmokeColor,
                           QObject::tr("The smoke's colour. With Smoke Color Mode at Constant it is multiplied by the "
                                       "diffuse volume where there is one; at Ramp, by Smoke Color Ramp."),
                           defaults.color);
    std::vector<ChoiceOption> modes;
    modes.push_back(option("constant", QObject::tr("Constant"), QObject::tr("Smoke Color, times the diffuse volume where there is one.")));
    modes.push_back(option("ramp", QObject::tr("Ramp"),
                           QObject::tr("Smoke Color times Smoke Color Ramp at the density mapped from Smoke Density Range.")));
    _smokeColorMode = geoOpsAddChoiceKnob(holder, parent, qLabelOf(kPyroBakeParamSmokeColorMode), kPyroBakeParamSmokeColorMode,
                                          QObject::tr("How the smoke colour volume is made."), modes, (int)defaults.colorMode);
    _densityRange = addRange(holder, parent, kPyroBakeParamDensityRange,
                             QObject::tr("The densities mapped to the start and the end of Smoke Color Ramp; values outside "
                                         "are clamped. With both equal, densities from that value up map to the end and the "
                                         "rest to the start."),
                             defaults.densityRange);
    _computeDensityRange = addComputeButton(holder, parent, kPyroBakeParamComputeDensityRange, QObject::tr("Smoke Volume"));
    _smokeColorRamp = addColorRamp(holder, parent, kPyroBakeParamSmokeColorRamp,
                                   QObject::tr("The smoke colour by density mapped from Smoke Density Range, one curve per "
                                               "channel."),
                                   kGreyRamp, 2);
    _shadowColor = addColor(holder, parent, kPyroBakeParamShadowColor,
                            QObject::tr("The colour of the smoke's shadows. The volume material does not read it yet, so it does not "
                                        "change the render."),
                            defaults.shadowColor);
    _shadowDensity = geoOpsAddDoubleKnob(holder, parent, qLabelOf(kPyroBakeParamShadowDensity), kPyroBakeParamShadowDensity,
                                         QObject::tr("Scales the density the smoke's shadows are cast with: below 1 lets more light "
                                                     "through. The volume material does not read it yet, so it does not "
                                                     "change the render."),
                                         1, defaults.shadowDensity, 0., 2.);
    _ambientShadowScale = geoOpsAddDoubleKnob(holder, parent, qLabelOf(kPyroBakeParamAmbientShadowScale),
                                              kPyroBakeParamAmbientShadowScale,
                                              QObject::tr("Scales how much the smoke shadows the ambient light. The volume material does "
                                                          "not read it yet, so it does not change the render."),
                                              1, defaults.ambientShadowScale, 0., 2.);
    ownCreated(holder, before);
}

void
PyroBakeLookKnobs::addBlackbodyKnobs(KnobHolder* holder,
                                     const GeoOpsKnobParent& parent,
                                     const char* prefix,
                                     BlackbodyKnobs* knobs)
{
    const PyroBakeBlackbody defaults;
    const std::string scaleName = joined(prefix, "TemperatureScale");
    knobs->temperatureScale = geoOpsAddDoubleKnob(holder, parent, qLabelOf(scaleName), scaleName.c_str(),
                                                  QObject::tr("Multiplies the source value before it is mapped to kelvin. "
                                                              "Blackbody colour modes only."),
                                                  1, defaults.temperatureScale, 0., 10.);
    const std::string at0Name = joined(prefix, "TemperatureAt0");
    knobs->temperatureAt0 = geoOpsAddDoubleKnob(holder, parent, qLabelOf(at0Name), at0Name.c_str(),
                                                QObject::tr("The temperature in kelvin a scaled source value of 0 maps to. "
                                                            "Blackbody colour modes only."),
                                                1, defaults.kelvinAt0, 0., 10000.);
    const std::string at1Name = joined(prefix, "TemperatureAt1");
    knobs->temperatureAt1 = geoOpsAddDoubleKnob(holder, parent, qLabelOf(at1Name), at1Name.c_str(),
                                                QObject::tr("The temperature in kelvin a scaled source value of 1 maps to; "
                                                            "other values map along the same line. Blackbody colour modes "
                                                            "only."),
                                                1, defaults.kelvinAt1, 0., 10000.);
    const std::string toneName = capitalised("enable", prefix, "ToneMapping");
    knobs->toneMapping = geoOpsAddBoolKnob(holder, parent, qLabelOf(toneName), toneName.c_str(),
                                           QObject::tr("Physical Blackbody only: scales the colour by the blackbody's "
                                                       "brightness, relative to 2000 K, through a curve that compresses the "
                                                       "bright end toward 1. Off keeps a brightness of 1 at every "
                                                       "temperature."),
                                           defaults.toneMapping);
    const std::string adaptationName = joined(prefix, "Adaptation");
    knobs->adaptation = geoOpsAddDoubleKnob(holder, parent, qLabelOf(adaptationName), adaptationName.c_str(),
                                            QObject::tr("Multiplies the brightness before the tone curve: higher brightens "
                                                        "the cooler parts."),
                                            1, defaults.adaptation, 0., 10.);
    const std::string burnName = joined(prefix, "Burn");
    knobs->burn = geoOpsAddDoubleKnob(holder, parent, qLabelOf(burnName), burnName.c_str(),
                                      QObject::tr("Lets the hottest parts climb past 1 instead of levelling off, burning "
                                                  "them out to white."),
                                      1, defaults.burn, 0., 1.);
}

void
PyroBakeLookKnobs::addMaskKnobs(KnobHolder* holder,
                                const GeoOpsKnobParent& parent,
                                const char* prefix,
                                MaskKnobs* knobs)
{
    const PyroBakeMask defaults;
    const std::string groupName = joined(prefix, "Masking");
    KnobGroupPtr group = addGroup(holder, parent, qLabelOf(groupName), groupName.c_str(), false);
    const std::string enableName = capitalised("enable", prefix, "Mask");
    KnobBoolPtr enable = geoOpsAddBoolKnob(holder, group, qLabelOf(enableName), enableName.c_str(),
                                           QObject::tr("Fades the emission by the mask volume: full where the mask is below "
                                                       "Mask Center minus half Mask Width, none above Mask Center plus half "
                                                       "of it."),
                                           defaults.enable);
    knobs->enable = enable;
    const std::string centerName = joined(prefix, "MaskCenter");
    knobs->center = geoOpsAddDoubleKnob(holder, group, qLabelOf(centerName), centerName.c_str(),
                                        QObject::tr("The mask value at the middle of the fade."), 1, defaults.center, 0., 1.);
    const std::string widthName = joined(prefix, "MaskWidth");
    knobs->width = geoOpsAddDoubleKnob(holder, group, qLabelOf(widthName), widthName.c_str(),
                                       QObject::tr("The span of mask values the fade covers. 0 cuts at Mask Center: "
                                                   "emission stays below it and goes at and above it."),
                                       1, defaults.width, 0., 1.);
    const std::string useRampName = capitalised("use", prefix, "MaskRamp");
    knobs->useRamp = geoOpsAddBoolKnob(holder, group, qLabelOf(useRampName), useRampName.c_str(),
                                       QObject::tr("Shapes the fade with the masking ramp instead of a straight line."),
                                       defaults.useRamp);
    const std::string rampName = joined(prefix, "MaskingRamp");
    knobs->ramp = addRamp(holder, group, rampName,
                          QObject::tr("The emission kept across the fade, from the bottom of the span on the left to its "
                                      "top on the right."),
                          1., 0.);
    for (const KnobIPtr& field : { KnobIPtr(knobs->center.lock()), KnobIPtr(knobs->width.lock()), KnobIPtr(knobs->useRamp.lock()),
                                   KnobIPtr(knobs->ramp.lock()) }) {
        geoOpsEnableWhen(enable, field);
    }
}

void
PyroBakeLookKnobs::createScatter(KnobHolder* holder,
                                 const GeoOpsKnobParent& parent)
{
    const std::vector<KnobIPtr> before = holder->getKnobs_mt_safe();
    _hasScatter = true;
    const PyroBakeScatter defaults;
    _enableScatter = geoOpsAddBoolKnob(holder, parent, qLabelOf(kPyroBakeParamEnableScatter), kPyroBakeParamEnableScatter,
                                       QObject::tr("Writes the scatter volume: the colour of the scatter source, blurred, so "
                                                   "light from the fire seems to spread through the smoke around it. It is "
                                                   "added to the emission volume."),
                                       defaults.enable);
    const std::string intensityName = joined("scatter", "IntensityScale");
    _scatterIntensityScale = geoOpsAddDoubleKnob(holder, parent, qLabelOf(intensityName), intensityName.c_str(),
                                                 QObject::tr("Multiplies the scatter."), 1, defaults.intensityScale, 0., 10.);
    _hotCoreScale = geoOpsAddDoubleKnob(holder, parent, qLabelOf(kPyroBakeParamHotCoreScale), kPyroBakeParamHotCoreScale,
                                        QObject::tr("Brightens the scatter by its own brightness after the blur, so the core "
                                                    "of the glow stays hotter than its edges."),
                                        1, defaults.hotCoreScale, 0., 10.);
    const std::string modeName = joined("scatter", "ColorMode");
    _scatterColorMode = geoOpsAddChoiceKnob(holder, parent, qLabelOf(modeName), modeName.c_str(),
                                            QObject::tr("How the scatter source becomes a colour. The blackbody modes also "
                                                        "fade it by the source value mapped from Scatter Source Range."),
                                            colorModeOptions(), (int)defaults.colorMode);
    const std::string rangeName = joined("scatter", "SourceRange");
    _scatterSourceRange = addRange(holder, parent, rangeName,
                                   QObject::tr("The scatter source values mapped to the start and the end of Scatter Color "
                                               "Ramp; values outside are clamped."),
                                   defaults.sourceRange);
    _computeScatterSourceRange = addComputeButton(holder, parent, "computeScatterSourceRange", QObject::tr("Scatter Source Volume"));
    _scatterColorRamp = addColorRamp(holder, parent, joined("scatter", "ColorRamp"),
                                     QObject::tr("The scatter colour by source value mapped from Scatter Source Range, one "
                                                 "curve per channel. Ramp mode only."),
                                     kFireRamp, 5);
    addBlackbodyKnobs(holder, parent, "scatter", &_scatterBlackbody);

    KnobGroupPtr blur = addGroup(holder, parent, qLabelOf("scatterBlur"), "scatterBlur", true);
    KnobBoolPtr blurOn = geoOpsAddBoolKnob(holder, blur, qLabelOf(kPyroBakeParamBlurScatter), kPyroBakeParamBlurScatter,
                                           QObject::tr("Blurs the scatter with repeated box filters."), defaults.blur);
    _blurScatter = blurOn;
    _useBlurSteps = geoOpsAddBoolKnob(holder, blur, qLabelOf(kPyroBakeParamUseBlurSteps), kPyroBakeParamUseBlurSteps,
                                      QObject::tr("Averages several blurs, each with twice the radius of the one before and "
                                                  "weighed by Blur Step Falloff, for a glow with a long soft tail."),
                                      defaults.useBlurSteps);
    _numberOfBlurSteps = geoOpsAddIntKnob(holder, blur, qLabelOf(kPyroBakeParamNumberOfBlurSteps), kPyroBakeParamNumberOfBlurSteps,
                                          QObject::tr("How many blurs Use Blur Steps averages."), defaults.blurSteps, 1, 8, 6);
    _blurStepFalloff = geoOpsAddDoubleKnob(holder, blur, qLabelOf(kPyroBakeParamBlurStepFalloff), kPyroBakeParamBlurStepFalloff,
                                           QObject::tr("The weight of each blur step relative to the one before."), 1,
                                           defaults.blurStepFalloff, 0., 1.);
    _useWorldSpaceRadiusUnits = geoOpsAddBoolKnob(holder, blur, qLabelOf(kPyroBakeParamUseWorldSpaceRadiusUnits),
                                                  kPyroBakeParamUseWorldSpaceRadiusUnits,
                                                  QObject::tr("Gives the blur radius in world units with Filter Radius, so it "
                                                              "does not change with the voxel size. Off gives it in voxels "
                                                              "with Filter Voxel Radius."),
                                                  defaults.useWorldSpaceRadius);
    _filterVoxelRadius = geoOpsAddDoubleKnob(holder, blur, qLabelOf(kPyroBakeParamFilterVoxelRadius), kPyroBakeParamFilterVoxelRadius,
                                             QObject::tr("The box radius in voxels of the scatter volume, rounded to whole "
                                                         "voxels."),
                                             1, defaults.filterVoxelRadius, 0., 10.);
    _filterRadius = geoOpsAddDoubleKnob(holder, blur, qLabelOf(kPyroBakeParamFilterRadius), kPyroBakeParamFilterRadius,
                                        QObject::tr("The box radius in world units, rounded to whole voxels of the scatter "
                                                    "volume."),
                                        1, defaults.filterRadius, 0., 2.);
    _blurIterations = geoOpsAddIntKnob(holder, blur, qLabelOf(kPyroBakeParamBlurIterations), kPyroBakeParamBlurIterations,
                                       QObject::tr("How many times the box filter runs; three or more look close to a "
                                                   "Gaussian."),
                                       defaults.blurIterations, 1, 16, 8);
    _downsample = geoOpsAddIntKnob(holder, blur, qLabelOf(kPyroBakeParamDownsample), kPyroBakeParamDownsample,
                                   QObject::tr("Makes the scatter volume's voxels this many source voxels across, averaged, "
                                               "so wide blurs cost less."),
                                   defaults.downsample, 1, 16, 8);
    for (const KnobIPtr& field : { KnobIPtr(_useBlurSteps.lock()), KnobIPtr(_numberOfBlurSteps.lock()), KnobIPtr(_blurStepFalloff.lock()),
                                   KnobIPtr(_useWorldSpaceRadiusUnits.lock()), KnobIPtr(_filterVoxelRadius.lock()),
                                   KnobIPtr(_filterRadius.lock()), KnobIPtr(_blurIterations.lock()) }) {
        geoOpsEnableWhen(blurOn, field);
    }

    addMaskKnobs(holder, parent, "scatter", &_scatterMask);
    ownCreated(holder, before);
}

void
PyroBakeLookKnobs::createFire(KnobHolder* holder,
                              const GeoOpsKnobParent& parent)
{
    const std::vector<KnobIPtr> before = holder->getKnobs_mt_safe();
    _hasFire = true;
    createFireKnobs(holder, parent, "fire", true, &_fire);
    ownCreated(holder, before);
}

void
PyroBakeLookKnobs::createSecondFire(KnobHolder* holder,
                                    const GeoOpsKnobParent& parent)
{
    const std::vector<KnobIPtr> before = holder->getKnobs_mt_safe();
    _hasSecondFire = true;
    createFireKnobs(holder, parent, "secondFire", false, &_secondFire);
    ownCreated(holder, before);
}

void
PyroBakeLookKnobs::createFireKnobs(KnobHolder* holder,
                                   const GeoOpsKnobParent& parent,
                                   const char* prefix,
                                   bool withMask,
                                   FireKnobs* knobs)
{
    PyroBakeFire defaults;
    const std::string enableName = capitalised("enable", prefix);
    knobs->enable = geoOpsAddBoolKnob(holder, parent, qLabelOf(enableName), enableName.c_str(),
                                      QObject::tr("Adds this fire's emission, its colour times its intensity, to the "
                                                  "emission volume."),
                                      withMask);
    const std::string scaleName = joined(prefix, "IntensityScale");
    knobs->intensityScale = geoOpsAddDoubleKnob(holder, parent, qLabelOf(scaleName), scaleName.c_str(),
                                                QObject::tr("Multiplies the fire's intensity."), 1, defaults.intensityScale, 0., 10.);
    std::vector<ChoiceOption> intensityModes;
    intensityModes.push_back(option("constant", QObject::tr("Constant"), QObject::tr("The intensity volume's value as it is.")));
    intensityModes.push_back(option("ramp", QObject::tr("Ramp"),
                                    QObject::tr("The intensity ramp at the intensity volume's value mapped from the source "
                                                "range.")));
    const std::string intensityModeName = joined(prefix, "IntensityMode");
    knobs->intensityMode = geoOpsAddChoiceKnob(holder, parent, qLabelOf(intensityModeName), intensityModeName.c_str(),
                                               QObject::tr("How the intensity volume becomes the fire's intensity."),
                                               intensityModes, (int)defaults.intensityMode);
    const std::string rangeName = joined(prefix, "SourceRange");
    knobs->sourceRange = addRange(holder, parent, rangeName,
                                  QObject::tr("The intensity volume values mapped to the start and the end of the intensity "
                                              "ramp; values outside are clamped."),
                                  defaults.intensityRange);
    knobs->computeSourceRange = addComputeButton(holder, parent, capitalised("compute", prefix, "SourceRange"),
                                                 QObject::tr("the intensity volume"));
    knobs->intensityRamp = addRamp(holder, parent, joined(prefix, "IntensityRamp"),
                                   QObject::tr("The intensity by intensity volume value mapped from the source range. Ramp "
                                               "mode only."),
                                   0., 1.);
    const std::string colorModeName = joined(prefix, "ColorMode");
    knobs->colorMode = geoOpsAddChoiceKnob(holder, parent, qLabelOf(colorModeName), colorModeName.c_str(),
                                           QObject::tr("How the colour volume becomes the fire's colour."), colorModeOptions(),
                                           (int)defaults.colorMode);
    const std::string colorRangeName = joined(prefix, "ColorRange");
    knobs->colorRange = addRange(holder, parent, colorRangeName,
                                 QObject::tr("The colour volume values mapped to the start and the end of the colour ramp; "
                                             "values outside are clamped. Ramp mode only."),
                                 defaults.colorRange);
    knobs->computeColorRange = addComputeButton(holder, parent, capitalised("compute", prefix, "ColorRange"),
                                                QObject::tr("the colour volume"));
    knobs->colorRamp = addColorRamp(holder, parent, joined(prefix, "ColorRamp"),
                                    QObject::tr("The fire colour by colour volume value mapped from the colour range, one "
                                                "curve per channel. Ramp mode only."),
                                    kFireRamp, 5);
    addBlackbodyKnobs(holder, parent, prefix, &knobs->blackbody);
    if (withMask) {
        addMaskKnobs(holder, parent, prefix, &knobs->mask);
    }
}

void
PyroBakeLookKnobs::createBindings(KnobHolder* holder,
                                  const GeoOpsKnobParent& parent)
{
    const std::vector<KnobIPtr> before = holder->getKnobs_mt_safe();
    const PyroBakeBindings d;
    struct Binding {
        KnobStringWPtr* knob;
        const char* name;
        const std::string* value;
        QString toolTip;
        bool shown;
    };
    const Binding bindings[] = {
        { &_smokeVolume, kPyroBakeParamSmokeVolume, &d.smokeVolume,
          QObject::tr("The density volume read for the smoke and written back scaled."), true },
        { &_diffuseVolume, kPyroBakeParamDiffuseVolume, &d.diffuseVolume,
          QObject::tr("A colour volume that tints the smoke with Smoke Color Mode at Constant. Ignored when there is none."), true },
        { &_smokeColorVolume, kPyroBakeParamSmokeColorVolume, &d.smokeColorVolume, QObject::tr("The smoke colour volume written."), true },
        { &_scatterSourceVolume, kPyroBakeParamScatterSourceVolume, &d.scatterSourceVolume,
          QObject::tr("The volume the scatter is made from, usually temperature or flame."), _hasScatter },
        { &_scatterVolume, kPyroBakeParamScatterVolume, &d.scatterVolume, QObject::tr("The scatter volume written."), _hasScatter },
        { &_scatterMaskVolume, kPyroBakeParamScatterMaskVolume, &d.scatterMaskVolume,
          QObject::tr("The volume Scatter Masking reads."), _hasScatter },
        { &_fireIntensityVolume, kPyroBakeParamFireIntensityVolume, &d.fireIntensityVolume,
          QObject::tr("The volume the fire's intensity is read from."), _hasFire },
        { &_fireColorVolume, kPyroBakeParamFireColorVolume, &d.fireColorVolume,
          QObject::tr("The volume the fire's colour is read from."), _hasFire },
        { &_fireMaskVolume, kPyroBakeParamFireMaskVolume, &d.fireMaskVolume, QObject::tr("The volume Fire Masking reads."), _hasFire },
        { &_secondFireIntensityVolume, kPyroBakeParamSecondFireIntensityVolume, &d.secondFireIntensityVolume,
          QObject::tr("The volume the second fire's intensity is read from."), _hasSecondFire },
        { &_secondFireColorVolume, kPyroBakeParamSecondFireColorVolume, &d.secondFireColorVolume,
          QObject::tr("The volume the second fire's colour is read from."), _hasSecondFire },
        { &_emissionVolume, kPyroBakeParamEmissionVolume, &d.emissionVolume,
          QObject::tr("The emission volume written: scatter, fire and second fire summed."), true },
    };
    for (const Binding& b : bindings) {
        if (b.shown) {
            *b.knob = geoOpsAddStringKnob(holder, parent, qLabelOf(b.name), b.name, b.toolTip, *b.value);
        }
    }
    const PyroBakeParams defaults;
    _bakeEmissionVolume = geoOpsAddBoolKnob(holder, parent, qLabelOf(kPyroBakeParamBakeEmissionVolume),
                                            kPyroBakeParamBakeEmissionVolume,
                                            QObject::tr("Writes the emission volume. Off leaves only the scatter volume holding "
                                                        "the scatter, and the fires unbaked."),
                                            defaults.bakeEmissionVolume);
    KnobBoolPtr fireDensity = geoOpsAddBoolKnob(holder, parent, qLabelOf(kPyroBakeParamBakeFireDensity), kPyroBakeParamBakeFireDensity,
                                                QObject::tr("Raises the smoke density to the fires' intensity times Fire "
                                                            "Density Scale where that is higher, so fire without smoke still "
                                                            "has the density a renderer needs to draw it."),
                                                defaults.bakeFireDensity);
    _bakeFireDensity = fireDensity;
    KnobDoublePtr fireScale = geoOpsAddDoubleKnob(holder, parent, qLabelOf(kPyroBakeParamFireDensityScale),
                                                  kPyroBakeParamFireDensityScale,
                                                  QObject::tr("Multiplies the fires' intensity before Bake Fire Density "
                                                              "compares it with the density."),
                                                  1, defaults.fireDensityScale, 0., 10.);
    geoOpsEnableWhen(fireDensity, fireScale);
    _fireDensityScale = fireScale;
    ownCreated(holder, before);
}

void
PyroBakeLookKnobs::applyInitialize(int preset)
{
    if (preset == eInitializeCustom) {
        return;
    }
    const bool lit = (preset != eInitializeSmoke);
    const int mode = (preset == eInitializeBlackbodyFire) ? (int)ePyroBakeColorModePhysicalBlackbody : (int)ePyroBakeColorModeRamp;
    const bool toneMapping = (preset == eInitializeBlackbodyFire);
    setKnob(_enableSmoke, true);
    setKnob(_enableScatter, lit);
    setKnob(_fire.enable, lit);
    setKnob(_secondFire.enable, false);
    setKnob(_scatterColorMode, mode);
    setKnob(_fire.colorMode, mode);
    setKnob(_scatterBlackbody.toneMapping, toneMapping);
    setKnob(_fire.blackbody.toneMapping, toneMapping);
}

void
PyroBakeLookKnobs::setLastInput(const GeoDetailConstPtr& input) const
{
    std::lock_guard<std::mutex> lock(_lastInputMutex);
    _lastInput = input;
}

bool
PyroBakeLookKnobs::computeRange(KnobI* button,
                                const NodePtr& node)
{
    struct Target {
        KnobButtonWPtr button;
        KnobDoubleWPtr range;
        KnobStringWPtr volume;
    };
    const Target targets[] = {
        { _computeDensityRange, _densityRange, _smokeVolume },
        { _computeScatterSourceRange, _scatterSourceRange, _scatterSourceVolume },
        { _fire.computeSourceRange, _fire.sourceRange, _fireIntensityVolume },
        { _fire.computeColorRange, _fire.colorRange, _fireColorVolume },
        { _secondFire.computeSourceRange, _secondFire.sourceRange, _secondFireIntensityVolume },
        { _secondFire.computeColorRange, _secondFire.colorRange, _secondFireColorVolume },
    };
    for (const Target& t : targets) {
        const KnobButtonPtr b = t.button.lock();
        if (!b || (b.get() != button)) {
            continue;
        }
        const KnobDoublePtr range = t.range.lock();
        const KnobStringPtr volume = t.volume.lock();
        if (!range || !volume) {
            return true;
        }
        GeoDetailConstPtr input;
        {
            std::lock_guard<std::mutex> lock(_lastInputMutex);
            input = _lastInput;
        }
        const std::string name = volume->getValue();
        std::array<double, 2> found;
        if (!input || !pyroBakeVolumeRange(*input, name, &found)) {
            if (node) {
                node->setQuietInfoMessage(QObject::tr("Compute Range found no float volume named \"%1\" in the last input "
                                                      "rendered.")
                                              .arg(QString::fromStdString(name))
                                              .toStdString());
            }

            return true;
        }
        range->setValue(found[0], ViewSpec::all(), 0);
        range->setValue(found[1], ViewSpec::all(), 1);

        return true;
    }

    return false;
}

bool
PyroBakeLookKnobs::knobChanged(KnobI* k,
                               ValueChangedReasonEnum reason,
                               const NodePtr& node)
{
    const KnobChoicePtr initialize = _initialize.lock();
    if (initialize && (k == initialize.get())) {
        // A load restores the controls the preset once set; only an edit applies it again.
        const bool restoring = node && node->isRestoringKnobs();
        if (!restoring && (reason != eValueChangedReasonTimeChanged) && (reason != eValueChangedReasonSlaveRefresh)) {
            applyInitialize(initialize->getValue());
        }

        return true;
    }

    return computeRange(k, node);
}

PyroBakeBlackbody
PyroBakeLookKnobs::readBlackbody(const BlackbodyKnobs& knobs,
                                 double time,
                                 ViewSpec view) const
{
    PyroBakeBlackbody b;
    b.temperatureScale = geoKnobValueAt<double>(knobs.temperatureScale, b.temperatureScale, time, view);
    b.kelvinAt0 = geoKnobValueAt<double>(knobs.temperatureAt0, b.kelvinAt0, time, view);
    b.kelvinAt1 = geoKnobValueAt<double>(knobs.temperatureAt1, b.kelvinAt1, time, view);
    b.toneMapping = geoKnobValueAt<bool>(knobs.toneMapping, b.toneMapping, time, view);
    b.adaptation = geoKnobValueAt<double>(knobs.adaptation, b.adaptation, time, view);
    b.burn = geoKnobValueAt<double>(knobs.burn, b.burn, time, view);

    return b;
}

PyroBakeMask
PyroBakeLookKnobs::readMask(const MaskKnobs& knobs,
                            double time,
                            ViewSpec view) const
{
    PyroBakeMask m;
    m.enable = geoKnobValueAt<bool>(knobs.enable, m.enable, time, view);
    m.center = geoKnobValueAt<double>(knobs.center, m.center, time, view);
    m.width = geoKnobValueAt<double>(knobs.width, m.width, time, view);
    m.useRamp = geoKnobValueAt<bool>(knobs.useRamp, m.useRamp, time, view);
    if (m.enable && m.useRamp) {
        m.ramp = sampledCurve(knobs.ramp);
    }

    return m;
}

PyroBakeFire
PyroBakeLookKnobs::readFire(const FireKnobs& knobs,
                            double time,
                            ViewSpec view) const
{
    PyroBakeFire f;
    f.enable = geoKnobValueAt<bool>(knobs.enable, f.enable, time, view);
    f.intensityScale = geoKnobValueAt<double>(knobs.intensityScale, f.intensityScale, time, view);
    f.intensityMode = (geoKnobValueAt<int>(knobs.intensityMode, (int)f.intensityMode, time, view) == 0) ? ePyroBakeIntensityModeConstant
                                                                                                        : ePyroBakeIntensityModeRamp;
    f.intensityRange = rangeAt(knobs.sourceRange, f.intensityRange, time, view);
    f.colorMode = colorModeFromIndex(geoKnobValueAt<int>(knobs.colorMode, (int)f.colorMode, time, view));
    f.colorRange = rangeAt(knobs.colorRange, f.colorRange, time, view);
    f.blackbody = readBlackbody(knobs.blackbody, time, view);
    f.mask = readMask(knobs.mask, time, view);
    if (f.enable) {
        if (f.intensityMode == ePyroBakeIntensityModeRamp) {
            f.intensityRamp = sampledCurve(knobs.intensityRamp);
        }
        if (f.colorMode == ePyroBakeColorModeRamp) {
            f.colorRamp = sampledColorCurve(knobs.colorRamp);
        }
    }

    return f;
}

bool
PyroBakeLookKnobs::readAssignMaterial(double time,
                                      ViewSpec view) const
{
    return geoKnobValueAt<bool>(_assignMaterial, false, time, view);
}

std::string
PyroBakeLookKnobs::readMaterialPath(double time,
                                    ViewSpec view) const
{
    return geoKnobValueAt<std::string>(_materialPath, std::string(), time, view);
}

int
PyroBakeLookKnobs::readMaxVisResolution(double time,
                                        ViewSpec view) const
{
    if (!geoKnobValueAt<bool>(_enableMaxVisResolution, false, time, view)) {
        return 0;
    }

    return geoKnobValueAt<int>(_maxVisResolution, 0, time, view);
}

PyroBakeParams
PyroBakeLookKnobs::readParams(double time,
                              ViewSpec view) const
{
    PyroBakeParams p;

    PyroBakeSmoke& s = p.smoke;
    s.enable = geoKnobValueAt<bool>(_enableSmoke, s.enable, time, view);
    s.densityScale = geoKnobValueAt<double>(_densityScale, s.densityScale, time, view);
    s.color = colorAt(_smokeColor, s.color, time, view);
    s.colorMode = (geoKnobValueAt<int>(_smokeColorMode, (int)s.colorMode, time, view) == 1) ? ePyroBakeSmokeColorModeRamp
                                                                                            : ePyroBakeSmokeColorModeConstant;
    s.densityRange = rangeAt(_densityRange, s.densityRange, time, view);
    if (s.enable && (s.colorMode == ePyroBakeSmokeColorModeRamp)) {
        s.colorRamp = sampledColorCurve(_smokeColorRamp);
    }
    s.shadowColor = colorAt(_shadowColor, s.shadowColor, time, view);
    s.shadowDensity = geoKnobValueAt<double>(_shadowDensity, s.shadowDensity, time, view);
    s.ambientShadowScale = geoKnobValueAt<double>(_ambientShadowScale, s.ambientShadowScale, time, view);

    PyroBakeScatter& c = p.scatter;
    c.enable = _hasScatter && geoKnobValueAt<bool>(_enableScatter, c.enable, time, view);
    c.intensityScale = geoKnobValueAt<double>(_scatterIntensityScale, c.intensityScale, time, view);
    c.hotCoreScale = geoKnobValueAt<double>(_hotCoreScale, c.hotCoreScale, time, view);
    c.colorMode = colorModeFromIndex(geoKnobValueAt<int>(_scatterColorMode, (int)c.colorMode, time, view));
    c.sourceRange = rangeAt(_scatterSourceRange, c.sourceRange, time, view);
    if (c.enable && (c.colorMode == ePyroBakeColorModeRamp)) {
        c.colorRamp = sampledColorCurve(_scatterColorRamp);
    }
    c.blackbody = readBlackbody(_scatterBlackbody, time, view);
    c.blur = geoKnobValueAt<bool>(_blurScatter, c.blur, time, view);
    c.useBlurSteps = geoKnobValueAt<bool>(_useBlurSteps, c.useBlurSteps, time, view);
    c.blurSteps = geoKnobValueAt<int>(_numberOfBlurSteps, c.blurSteps, time, view);
    c.blurStepFalloff = geoKnobValueAt<double>(_blurStepFalloff, c.blurStepFalloff, time, view);
    c.useWorldSpaceRadius = geoKnobValueAt<bool>(_useWorldSpaceRadiusUnits, c.useWorldSpaceRadius, time, view);
    c.filterVoxelRadius = geoKnobValueAt<double>(_filterVoxelRadius, c.filterVoxelRadius, time, view);
    c.filterRadius = geoKnobValueAt<double>(_filterRadius, c.filterRadius, time, view);
    c.blurIterations = geoKnobValueAt<int>(_blurIterations, c.blurIterations, time, view);
    c.downsample = std::max(1, geoKnobValueAt<int>(_downsample, c.downsample, time, view));
    c.mask = readMask(_scatterMask, time, view);

    p.fire = readFire(_fire, time, view);
    p.fire.enable = p.fire.enable && _hasFire;
    p.secondFire = readFire(_secondFire, time, view);
    p.secondFire.enable = p.secondFire.enable && _hasSecondFire;
    p.secondFire.mask = PyroBakeMask();

    PyroBakeBindings& b = p.bindings;
    b.smokeVolume = geoKnobValueAt<std::string>(_smokeVolume, b.smokeVolume, time, view);
    b.diffuseVolume = geoKnobValueAt<std::string>(_diffuseVolume, b.diffuseVolume, time, view);
    b.smokeColorVolume = geoKnobValueAt<std::string>(_smokeColorVolume, b.smokeColorVolume, time, view);
    b.scatterSourceVolume = geoKnobValueAt<std::string>(_scatterSourceVolume, b.scatterSourceVolume, time, view);
    b.scatterVolume = geoKnobValueAt<std::string>(_scatterVolume, b.scatterVolume, time, view);
    b.scatterMaskVolume = geoKnobValueAt<std::string>(_scatterMaskVolume, b.scatterMaskVolume, time, view);
    b.fireIntensityVolume = geoKnobValueAt<std::string>(_fireIntensityVolume, b.fireIntensityVolume, time, view);
    b.fireColorVolume = geoKnobValueAt<std::string>(_fireColorVolume, b.fireColorVolume, time, view);
    b.fireMaskVolume = geoKnobValueAt<std::string>(_fireMaskVolume, b.fireMaskVolume, time, view);
    b.secondFireIntensityVolume = geoKnobValueAt<std::string>(_secondFireIntensityVolume, b.secondFireIntensityVolume, time, view);
    b.secondFireColorVolume = geoKnobValueAt<std::string>(_secondFireColorVolume, b.secondFireColorVolume, time, view);
    b.emissionVolume = geoKnobValueAt<std::string>(_emissionVolume, b.emissionVolume, time, view);

    p.bakeEmissionVolume = geoKnobValueAt<bool>(_bakeEmissionVolume, p.bakeEmissionVolume, time, view);
    p.bakeFireDensity = geoKnobValueAt<bool>(_bakeFireDensity, p.bakeFireDensity, time, view);
    p.fireDensityScale = geoKnobValueAt<double>(_fireDensityScale, p.fireDensityScale, time, view);

    return p;
}

PyroBakeVolume::PyroBakeVolume(NodePtr node)
    : NativeEffectBase(node)
{
}

PyroBakeVolume::~PyroBakeVolume()
{
}

const NodeSpec*
PyroBakeVolume::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PyroBakeVolume::initializeKnobs()
{
    const KnobPagePtr general = createKnob<KnobPage>(tr("General").toStdString());
    std::vector<ChoiceOption> setups;
    const std::vector<PyroQuickSetupInfo>& setupInfos = pyroBakeQuickSetupInfos();
    for (std::size_t i = 0; i < setupInfos.size(); ++i) {
        setups.push_back(ChoiceOption(setupInfos[i].id, tr(setupInfos[i].label).toStdString(), tr(setupInfos[i].description).toStdString()));
    }
    const KnobChoicePtr quickSetup = geoAddChoiceKnob(this, general, tr("Quick Setup").toStdString(), kPyroBakeParamQuickSetup,
                                                      tr("Builds the nodes and sets the parameters for a common step around this node, as one "
                                                         "undoable step. The menu returns to None.")
                                                          .toStdString(),
                                                      setups, 0);
    quickSetup->setHashExempt(true);
    quickSetup->setIsPersistent(false);
    _quickSetup = quickSetup;
    _look.createInitialize(this, general);
    _look.createAssignMaterial(this, general);
    _look.createMaxVisResolution(this, general);
    _look.createSmoke(this, createKnob<KnobPage>(tr("Smoke").toStdString()));
    _look.createScatter(this, createKnob<KnobPage>(tr("Scatter").toStdString()));
    _look.createFire(this, createKnob<KnobPage>(tr("Fire").toStdString()));
    _look.createSecondFire(this, createKnob<KnobPage>(tr("Second Fire").toStdString()));
    _look.createBindings(this, createKnob<KnobPage>(tr("Bindings").toStdString()));
}

bool
PyroBakeVolume::knobChanged(KnobI* k,
                            ValueChangedReasonEnum reason,
                            ViewSpec /*view*/,
                            double /*time*/,
                            bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr quickSetup = _quickSetup.lock();
    if (quickSetup && (k == quickSetup.get())) {
        runQuickSetup(quickSetup, reason);

        return true;
    }

    return _look.knobChanged(k, reason, getNode());
}

void
PyroBakeVolume::runQuickSetup(const KnobChoicePtr& menu,
                              ValueChangedReasonEnum reason)
{
    const int index = menu->getValue();
    const NodePtr node = getNode();
    const std::vector<PyroQuickSetupInfo>& infos = pyroBakeQuickSetupInfos();

    if ((index <= 0) || ((std::size_t)index >= infos.size()) || !node || node->isRestoringKnobs() || (reason == eValueChangedReasonTimeChanged) || (reason == eValueChangedReasonSlaveRefresh)) {
        return;
    }
    const PyroQuickSetupEnum setup = infos[(std::size_t)index].setup;
    ignore_result(menu->setValue(0));
    std::string error;
    const std::shared_ptr<PyroQuickSetupCommand> command = PyroQuickSetupCommand::create(setup, node, node->getGroup(), &error);
    if (!command) {
        setPersistentMessage(eMessageTypeError, error);

        return;
    }
    node->pushUndoCommand(command);
}

PyroBakeParams
PyroBakeVolume::readParams(double time,
                           ViewSpec view) const
{
    return _look.readParams(time, view);
}

StatusEnum
PyroBakeVolume::renderGeometry(const GeoRenderActionArgs& args,
                               GeoDetailConstPtr* outputDetail,
                               std::string* errorMessage)
{
    const PyroBakeParams params = readParams(args.time, args.view);
    const bool assignMaterial = _look.readAssignMaterial(args.time, args.view);
    const std::string materialPath = assignMaterial ? _look.readMaterialPath(args.time, args.view) : std::string();
    const int maxVisResolution = _look.readMaxVisResolution(args.time, args.view);
    _look.setLastInput(args.getInputDetail(0));
    const NodePtr node = getNode();
    const GeoVDBAbortFunc stop = [this]() {
        return aborted();
    };
    std::vector<std::string> notes;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& detail, std::string* error) {
        try {
            GeoVDBConvertResult result;
            if (!pyroBake(detail.detail(), params, &result, error, stop)) {
                return eStatusFailed;
            }
            pyroBakeApply(detail, result);
            if (maxVisResolution > 0) {
                (void)pyroBakeAddProxy(detail, maxVisResolution);
            }
            if (!materialPath.empty()) {
                PyroBakeLookKnobs::stampMaterialPath(detail, materialPath);
            }
            notes = result.notes;

            return eStatusOK;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
    if (status == eStatusOK) {
        // One message slot per node: the info notes would replace a separately posted warning.
        if (assignMaterial && materialPath.empty()) {
            notes.insert(notes.begin(), PyroBakeLookKnobs::assignMaterialWarning());
            setPersistentMessage(eMessageTypeWarning, geoJoinNotes(notes));
        } else {
            clearPersistentMessage(false);
            if (node) {
                node->setQuietInfoMessage(geoJoinNotes(notes));
            }
        }
    }

    return status;
}

NATRON_NAMESPACE_EXIT
