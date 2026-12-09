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

#include "LensCorrect.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <sstream>
#include <utility>
#include <vector>

#include <lensfun.h>

#include <QtCore/QString>
#include <QtCore/QStringList>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Image.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/IO/RawMetadata.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/Nodes/Image/ResampleExecutor.h"
#include "Engine/Nodes/Image/StagePlan.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/Transform/LensfunRuntime.h"
#include "Engine/Nodes/Transform/WarpGpu.h"
#include "Engine/PoolParallelFor.h"
#include "Engine/TimeLine.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {
void
setSecretAndDisabled(const KnobIPtr& knob,
                     bool secret)
{
    if (!knob) {
        return;
    }
    knob->setSecret(secret);
    knob->setAllDimensionsEnabled(!secret);
}

void
setEnabled(const KnobIPtr& knob,
           bool enabled)
{
    if (knob) {
        knob->setAllDimensionsEnabled(enabled);
    }
}

// A number the metadata holds as a double or an integer; 0 when it holds neither.
double
metadataNumber(const ImageMetadata& metadata,
               const char* key)
{
    if (const std::optional<double> d = metadata.getDouble(key)) {
        return *d;
    }
    if (const std::optional<int> i = metadata.getInt(key)) {
        return (double)*i;
    }

    return 0.;
}

std::string
metadataString(const ImageMetadata& metadata,
               const char* key)
{
    const std::optional<std::string> s = metadata.getString(key);

    return s ? *s : std::string();
}

std::string
trimmed(const std::string& s)
{
    std::size_t b = 0;
    std::size_t e = s.size();

    while ((b < e) && std::isspace((unsigned char)s[b])) {
        ++b;
    }
    while ((e > b) && std::isspace((unsigned char)s[e - 1])) {
        --e;
    }

    return s.substr(b, e - b);
}

// darktable's _lens_sanitize: the lens name up to " or " or " (", which EXIF lens names list
// alternatives and notes behind.
std::string
sanitizeLens(const std::string& lens)
{
    const std::size_t orPos = lens.find(" or ");
    const std::size_t parenthesisPos = lens.find(" (");
    const std::size_t pos = std::min(orPos, parenthesisPos);

    if ((pos != std::string::npos) && (pos > 0)) {
        return lens.substr(0, pos);
    }

    return lens;
}

std::string
mlstr(const lfMLstr s)
{
    const char* c = lf_mlstr_get(s);

    return c ? std::string(c) : std::string();
}

std::string
formatNumber(double v)
{
    std::ostringstream ss;

    ss << v;

    return ss.str();
}

// darktable's manual vignette: v + mul tanh(b (1 - r)), held at r = 1 past the corner.
float
manualVignette(float strength,
               float radius,
               float steepness,
               float r)
{
    const double b = 1.0 + radius * 10.0;
    const double v = steepness;
    const double mul = -v / std::tanh(b);
    const double rr = std::min(1.f, r);

    return std::max(0.f, 2.f * strength * (float)(v + mul * std::tanh(b * (1.0 - rr))));
}
} // namespace

LensCorrect::LensCorrect(NodePtr node)
    : StagedImageEffect(node)
{
}

LensCorrect::~LensCorrect()
{
}

const NodeSpec*
LensCorrect::nodeSpec() const
{
    return staticNodeSpec<kLensCorrectNodeSpec>();
}

const ImagePipelineSpec&
LensCorrect::imagePipelineSpec() const
{
    return staticImagePipelineSpec<kLensCorrectPipeline, kLensCorrectNodeSpec>();
}

std::string
LensCorrect::getInputHint(int inputNb) const
{
    switch (inputNb) {
    case kLensCorrectInputSource:
        return tr("The image to correct, whose metadata names its camera and lens.").toStdString();
    case kLensCorrectInputMask:
        return tr("The mask limiting where the correction applies.").toStdString();
    default:
        break;
    }

    return std::string();
}

void
LensCorrect::initializeKnobs()
{
    KnobPagePtr page = createControlsPage();

    KnobChoicePtr method = createKnob<KnobChoice>(tr("Method"));
    method->setName(kLensCorrectParamMethod);
    method->setHintToolTip(tr("Where the correction comes from."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kLensCorrectMethodLensfun, "Lensfun Database", tr("Correct with the lensfun database's profile of the camera and lens, plus the manual vignette.").toStdString()));
        options.push_back(ChoiceOption(kLensCorrectMethodVignette, "Manual Vignette Only", tr("Apply only the manual vignette.").toStdString()));
        method->populateChoices(options);
    }
    method->setDefaultValue(0);
    method->setAnimationEnabled(false);
    page->addKnob(method);
    _method = method;

    KnobChoicePtr mode = createKnob<KnobChoice>(tr("Mode"));
    mode->setName(kLensCorrectParamMode);
    mode->setHintToolTip(tr("Correct removes the lens's distortion, TCA and vignetting; Distort adds them, as when rendering "
                            "a CG element to match the plate."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kLensCorrectModeCorrect, "Correct", tr("Remove the lens's defects.").toStdString()));
        options.push_back(ChoiceOption(kLensCorrectModeDistort, "Distort", tr("Add the lens's defects.").toStdString()));
        mode->populateChoices(options);
    }
    mode->setDefaultValue(0);
    mode->setAnimationEnabled(false);
    page->addKnob(mode);
    _mode = mode;

    KnobBoolPtr correctDistortion = createKnob<KnobBool>(tr("Correct Distortion"));
    correctDistortion->setName(kLensCorrectParamCorrectDistortion);
    correctDistortion->setHintToolTip(tr("Correct the lens's geometric distortion."));
    correctDistortion->setDefaultValue(true);
    correctDistortion->setAnimationEnabled(false);
    correctDistortion->setAddNewLine(false);
    page->addKnob(correctDistortion);
    _correctDistortion = correctDistortion;

    KnobBoolPtr correctTCA = createKnob<KnobBool>(tr("Correct TCA"));
    correctTCA->setName(kLensCorrectParamCorrectTCA);
    correctTCA->setHintToolTip(tr("Correct the lens's transverse chromatic aberration: red and blue are moved onto green. "
                                  "Never applied to a monochrome image."));
    correctTCA->setDefaultValue(true);
    correctTCA->setAnimationEnabled(false);
    correctTCA->setAddNewLine(false);
    page->addKnob(correctTCA);
    _correctTCA = correctTCA;

    KnobBoolPtr correctVignetting = createKnob<KnobBool>(tr("Correct Vignetting"));
    correctVignetting->setName(kLensCorrectParamCorrectVignetting);
    correctVignetting->setHintToolTip(tr("Correct the lens's vignetting, which depends on the aperture and focus distance."));
    correctVignetting->setDefaultValue(true);
    correctVignetting->setAnimationEnabled(false);
    page->addKnob(correctVignetting);
    _correctVignetting = correctVignetting;

    KnobStringPtr camera = createKnob<KnobString>(tr("Camera"));
    camera->setName(kLensCorrectParamCamera);
    camera->setHintToolTip(tr("The camera model to look up in the lensfun database, as EXIF names it (\"Canon EOS 5D Mark III\"). "
                              "Empty: the Source's exif/Make and exif/Model metadata. The camera gives the crop factor."));
    camera->setAnimationEnabled(false);
    page->addKnob(camera);
    _camera = camera;

    KnobStringPtr lens = createKnob<KnobString>(tr("Lens"));
    lens->setName(kLensCorrectParamLens);
    lens->setHintToolTip(tr("The lens model to look up in the lensfun database (\"Canon EF 70-200mm f/2.8L IS II USM\"). "
                            "Empty: the Source's exif/LensModel metadata, or the lens of a fixed-lens camera."));
    lens->setAnimationEnabled(false);
    page->addKnob(lens);
    _lens = lens;

    KnobDoublePtr cropFactor = createKnob<KnobDouble>(tr("Crop Factor"));
    cropFactor->setName(kLensCorrectParamCropFactor);
    cropFactor->setHintToolTip(tr("The sensor's crop factor relative to 35 mm film. 0: the camera's, from the database."));
    cropFactor->setDefaultValue(0.);
    cropFactor->setMinimum(0.);
    cropFactor->setDisplayMinimum(0.);
    cropFactor->setDisplayMaximum(10.);
    page->addKnob(cropFactor);
    _cropFactor = cropFactor;

    KnobDoublePtr focalLength = createKnob<KnobDouble>(tr("Focal Length"));
    focalLength->setName(kLensCorrectParamFocalLength);
    focalLength->setHintToolTip(tr("The focal length, in mm. 0: the Source's exif/FocalLength metadata, else the lens's shortest."));
    focalLength->setDefaultValue(0.);
    focalLength->setMinimum(0.);
    focalLength->setDisplayMinimum(0.);
    focalLength->setDisplayMaximum(300.);
    page->addKnob(focalLength);
    _focalLength = focalLength;

    KnobDoublePtr aperture = createKnob<KnobDouble>(tr("Aperture"));
    aperture->setName(kLensCorrectParamAperture);
    aperture->setHintToolTip(tr("The f-number, which vignetting depends on. 0: the Source's exif/FNumber metadata, else the "
                                "lens's widest."));
    aperture->setDefaultValue(0.);
    aperture->setMinimum(0.);
    aperture->setDisplayMinimum(0.);
    aperture->setDisplayMaximum(32.);
    page->addKnob(aperture);
    _aperture = aperture;

    KnobDoublePtr distance = createKnob<KnobDouble>(tr("Distance"));
    distance->setName(kLensCorrectParamDistance);
    distance->setHintToolTip(tr("The focus distance, in metres, which vignetting depends on. 0: the Source's "
                                "exif/SubjectDistance metadata, else 1000."));
    distance->setDefaultValue(0.);
    distance->setMinimum(0.);
    distance->setDisplayMinimum(0.);
    distance->setDisplayMaximum(1000.);
    page->addKnob(distance);
    _distance = distance;

    KnobChoicePtr targetGeometry = createKnob<KnobChoice>(tr("Target Geometry"));
    targetGeometry->setName(kLensCorrectParamTargetGeometry);
    targetGeometry->setHintToolTip(tr("The projection to correct to. Same As Lens keeps the lens's own; another reprojects, "
                                      "for instance a fisheye to rectilinear."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kLensCorrectGeometryLens, "Same As Lens", tr("Keep the lens's projection.").toStdString()));
        options.push_back(ChoiceOption(kLensCorrectGeometryRectilinear, "Rectilinear", std::string()));
        options.push_back(ChoiceOption(kLensCorrectGeometryFisheye, "Fisheye", tr("Equidistant fisheye.").toStdString()));
        options.push_back(ChoiceOption(kLensCorrectGeometryPanoramic, "Panoramic", tr("Cylindrical panorama.").toStdString()));
        options.push_back(ChoiceOption(kLensCorrectGeometryEquirectangular, "Equirectangular", std::string()));
        options.push_back(ChoiceOption(kLensCorrectGeometryOrthographic, "Orthographic", tr("Orthographic fisheye.").toStdString()));
        options.push_back(ChoiceOption(kLensCorrectGeometryStereographic, "Stereographic", tr("Stereographic fisheye.").toStdString()));
        options.push_back(ChoiceOption(kLensCorrectGeometryEquisolid, "Equisolid", tr("Equisolid-angle fisheye.").toStdString()));
        options.push_back(ChoiceOption(kLensCorrectGeometryThoby, "Thoby", tr("Thoby fisheye.").toStdString()));
        targetGeometry->populateChoices(options);
    }
    targetGeometry->setDefaultValue(0);
    targetGeometry->setAnimationEnabled(false);
    page->addKnob(targetGeometry);
    _targetGeometry = targetGeometry;

    KnobBoolPtr autoScale = createKnob<KnobBool>(tr("Auto Scale"));
    autoScale->setName(kLensCorrectParamAutoScale);
    autoScale->setHintToolTip(tr("Scale the corrected image so that no empty border shows, as lensfun computes it."));
    autoScale->setDefaultValue(true);
    autoScale->setAnimationEnabled(false);
    autoScale->setAddNewLine(false);
    page->addKnob(autoScale);
    _autoScale = autoScale;

    KnobDoublePtr scale = createKnob<KnobDouble>(tr("Scale"));
    scale->setName(kLensCorrectParamScale);
    scale->setValueRole(eValueRoleScale);
    scale->setHintToolTip(tr("The scale of the corrected image, when Auto Scale is off."));
    scale->setDefaultValue(1.);
    scale->setMinimum(0.1);
    scale->setMaximum(2.);
    scale->setDisplayMinimum(0.1);
    scale->setDisplayMaximum(2.);
    page->addKnob(scale);
    _scale = scale;

    KnobBoolPtr tcaOverride = createKnob<KnobBool>(tr("TCA Override"));
    tcaOverride->setName(kLensCorrectParamTCAOverride);
    tcaOverride->setHintToolTip(tr("Replace the database's TCA with the linear one TCA Red and TCA Blue give."));
    tcaOverride->setDefaultValue(false);
    tcaOverride->setAnimationEnabled(false);
    page->addKnob(tcaOverride);
    _tcaOverride = tcaOverride;

    KnobDoublePtr tcaRed = createKnob<KnobDouble>(tr("TCA Red"));
    tcaRed->setName(kLensCorrectParamTCARed);
    tcaRed->setHintToolTip(tr("The scale of the red channel about the lens centre, relative to green."));
    tcaRed->setDefaultValue(1.);
    tcaRed->setMinimum(0.99);
    tcaRed->setMaximum(1.01);
    tcaRed->setDisplayMinimum(0.99);
    tcaRed->setDisplayMaximum(1.01);
    tcaRed->setIncrement(0.0001);
    tcaRed->setAddNewLine(false);
    page->addKnob(tcaRed);
    _tcaRed = tcaRed;

    KnobDoublePtr tcaBlue = createKnob<KnobDouble>(tr("TCA Blue"));
    tcaBlue->setName(kLensCorrectParamTCABlue);
    tcaBlue->setHintToolTip(tr("The scale of the blue channel about the lens centre, relative to green."));
    tcaBlue->setDefaultValue(1.);
    tcaBlue->setMinimum(0.99);
    tcaBlue->setMaximum(1.01);
    tcaBlue->setDisplayMinimum(0.99);
    tcaBlue->setDisplayMaximum(1.01);
    tcaBlue->setIncrement(0.0001);
    page->addKnob(tcaBlue);
    _tcaBlue = tcaBlue;

    KnobDoublePtr vignetteStrength = createKnob<KnobDouble>(tr("Vignette Strength"));
    vignetteStrength->setName(kLensCorrectParamVignetteStrength);
    vignetteStrength->setHintToolTip(tr("How much the manual vignette brightens the image towards its corners, before the "
                                        "lensfun correction. 0 turns it off."));
    vignetteStrength->setDefaultValue(0.);
    vignetteStrength->setMinimum(0.);
    vignetteStrength->setMaximum(1.);
    vignetteStrength->setDisplayMinimum(0.);
    vignetteStrength->setDisplayMaximum(1.);
    page->addKnob(vignetteStrength);
    _vignetteStrength = vignetteStrength;

    KnobDoublePtr vignetteRadius = createKnob<KnobDouble>(tr("Vignette Radius"));
    vignetteRadius->setName(kLensCorrectParamVignetteRadius);
    vignetteRadius->setHintToolTip(tr("How far from the centre the manual vignette starts: higher keeps more of the centre "
                                      "untouched."));
    vignetteRadius->setDefaultValue(0.5);
    vignetteRadius->setMinimum(0.);
    vignetteRadius->setMaximum(1.);
    vignetteRadius->setDisplayMinimum(0.);
    vignetteRadius->setDisplayMaximum(1.);
    page->addKnob(vignetteRadius);
    _vignetteRadius = vignetteRadius;

    KnobDoublePtr vignetteSteepness = createKnob<KnobDouble>(tr("Vignette Steepness"));
    vignetteSteepness->setName(kLensCorrectParamVignetteSteepness);
    vignetteSteepness->setHintToolTip(tr("How much the manual vignette brightens the corners, relative to its strength."));
    vignetteSteepness->setDefaultValue(0.5);
    vignetteSteepness->setMinimum(0.);
    vignetteSteepness->setMaximum(1.);
    vignetteSteepness->setDisplayMinimum(0.);
    vignetteSteepness->setDisplayMaximum(1.);
    page->addKnob(vignetteSteepness);
    _vignetteSteepness = vignetteSteepness;

    KnobBoolPtr showVignetteMask = createKnob<KnobBool>(tr("Show Vignette Mask"));
    showVignetteMask->setName(kLensCorrectParamShowVignetteMask);
    showVignetteMask->setHintToolTip(tr("Write the manual vignette's gain, minus one, to alpha, to see where it applies."));
    showVignetteMask->setDefaultValue(false);
    showVignetteMask->setAnimationEnabled(false);
    page->addKnob(showVignetteMask);
    _showVignetteMask = showVignetteMask;

    KnobChoicePtr filter = createKnob<KnobChoice>(tr(kResamplerParamFilterTypeLabel));
    filter->setName(kResamplerParamFilterType);
    filter->setHintToolTip(tr(kResamplerParamFilterTypeHint));
    {
        const std::vector<Resampler::ChoiceOption>& filters = Resampler::filterOptions();
        std::vector<ChoiceOption> options;
        for (std::size_t i = 0; i < filters.size(); ++i) {
            options.push_back(ChoiceOption(filters[i].id, filters[i].label, filters[i].hint));
        }
        filter->populateChoices(options);
    }
    filter->setDefaultValue((int)Resampler::eFilterCubic);
    filter->setAddNewLine(false);
    filter->setSpacingBetweenItems(1);
    page->addKnob(filter);
    _filter = filter;

    KnobBoolPtr clamp = createKnob<KnobBool>(tr(kResamplerParamFilterClampLabel));
    clamp->setName(kResamplerParamFilterClamp);
    clamp->setHintToolTip(tr(kResamplerParamFilterClampHint));
    clamp->setDefaultValue(false);
    clamp->setAddNewLine(false);
    clamp->setSpacingBetweenItems(1);
    page->addKnob(clamp);
    _clamp = clamp;

    _filterKnobs.create(this, page, filter, clamp);

    KnobStringPtr info = createKnob<KnobString>(tr("Info"));
    info->setName(kLensCorrectParamInfo);
    info->setHintToolTip(tr("What the lensfun database was searched for and found, and where each value came from: "
                            "knob, metadata, camera, lens or default."));
    info->setAsLabel();
    info->setIsPersistent(false);
    info->setEvaluateOnChange(false);
    page->addKnob(info);
    _info = info;

    addStageKnobs(page);
    updateVisibility();
} // LensCorrect::initializeKnobs

void
LensCorrect::updateVisibility()
{
    KnobChoicePtr method = _method.lock();
    const bool lensfun = !method || (method->getValue() == 0);
    const KnobIPtr lensfunKnobs[] = {
        _mode.lock(),
        _correctDistortion.lock(),
        _correctTCA.lock(),
        _correctVignetting.lock(),
        _camera.lock(),
        _lens.lock(),
        _cropFactor.lock(),
        _focalLength.lock(),
        _aperture.lock(),
        _distance.lock(),
        _targetGeometry.lock(),
        _autoScale.lock(),
        _scale.lock(),
        _tcaOverride.lock(),
        _tcaRed.lock(),
        _tcaBlue.lock(),
        _filter.lock(),
        _clamp.lock(),
    };
    for (const KnobIPtr& knob : lensfunKnobs) {
        setSecretAndDisabled(knob, !lensfun);
    }
    for (const KnobIPtr& knob : _filterKnobs.parameterKnobs()) {
        setSecretAndDisabled(knob, !lensfun);
    }
    if (!lensfun) {
        return;
    }
    KnobBoolPtr autoScale = _autoScale.lock();
    setEnabled(_scale.lock(), !autoScale || !autoScale->getValue());
    KnobBoolPtr tcaOverride = _tcaOverride.lock();
    const bool tca = tcaOverride && tcaOverride->getValue();
    setEnabled(_tcaRed.lock(), tca);
    setEnabled(_tcaBlue.lock(), tca);
    _filterKnobs.updateVisibility(getApp()->getTimeLine()->currentFrame(), ViewIdx(0));
}

void
LensCorrect::onKnobsLoaded()
{
    updateVisibility();
    refreshInfo();
}

void
LensCorrect::onInputChanged(int inputNo)
{
    StagedImageEffect::onInputChanged(inputNo);
    refreshInfo();
}

void
LensCorrect::onCurrentFrameMetadataChanged(const NodeMetadata& metadata)
{
    StagedImageEffect::onCurrentFrameMetadataChanged(metadata);
    refreshInfo();
}

bool
LensCorrect::knobChanged(KnobI* k,
                         ValueChangedReasonEnum /*reason*/,
                         ViewSpec /*view*/,
                         double /*time*/,
                         bool /*originatedFromMainThread*/)
{
    KnobStringPtr info = _info.lock();
    if (!k || (info && (k == info.get()))) {
        return false;
    }
    const KnobIPtr visibility[] = { _method.lock(), _autoScale.lock(), _tcaOverride.lock(), _filter.lock() };
    for (const KnobIPtr& knob : visibility) {
        if (knob && (k == knob.get())) {
            updateVisibility();
        }
    }
    const KnobIPtr lookupKnobs[] = {
        _method.lock(),
        _mode.lock(),
        _correctDistortion.lock(),
        _correctTCA.lock(),
        _correctVignetting.lock(),
        _camera.lock(),
        _lens.lock(),
        _cropFactor.lock(),
        _focalLength.lock(),
        _aperture.lock(),
        _distance.lock(),
    };
    for (const KnobIPtr& knob : lookupKnobs) {
        if (knob && (k == knob.get())) {
            refreshInfo();

            return true;
        }
    }

    return false;
}

LensCorrect::Lookup
LensCorrect::lookup(double time,
                    ViewIdx view)
{
    Lookup result;
    const ImageMetadata metadata = getSourceMetadata(time, view);

    KnobStringPtr cameraKnob = _camera.lock();
    KnobStringPtr lensKnob = _lens.lock();
    const std::string cameraTyped = cameraKnob ? trimmed(cameraKnob->getValueAtTime(time, 0, view)) : std::string();
    const std::string lensTyped = lensKnob ? trimmed(lensKnob->getValueAtTime(time, 0, view)) : std::string();

    // A typed camera is searched without a maker, as darktable does; the metadata's with its own.
    std::string maker;
    std::string model = cameraTyped;
    if (model.empty()) {
        maker = trimmed(metadataString(metadata, kExifMetadataMake));
        model = trimmed(metadataString(metadata, kExifMetadataModel));
        if (maker.empty()) {
            maker = trimmed(RawMetadata::getMake(metadata).value_or(std::string()));
        }
        if (model.empty()) {
            model = trimmed(RawMetadata::getModel(metadata).value_or(std::string()));
        }
    }
    const std::string lensName = lensTyped.empty() ? sanitizeLens(trimmed(metadataString(metadata, kExifMetadataLensModel))) : lensTyped;
    result.cameraQuery = maker.empty() ? model : (maker + " " + model);
    result.lensQuery = lensName;
    result.monochrome = RawMetadata::getMonochrome(metadata);

    Found found;
    {
        // The same name may be typed or metadata's, and only metadata's falls back below.
        const std::string key = maker + '\n' + model + '\n' + lensName + '\n' + (lensTyped.empty() ? '0' : '1');
        std::lock_guard<std::mutex> lock(_foundMutex);
        if (_hasFound && (_foundKey == key)) {
            found = _found;
        } else {
            std::string error;
            const lfDatabase* db = LensfunRuntime::database(&error);
            if (!db) {
                found.error = tr("The lensfun database could not be loaded: %1").arg(QString::fromUtf8(error.c_str())).toStdString();
            } else {
                std::lock_guard<std::mutex> queryLock(LensfunRuntime::queryMutex());
                const lfCamera* camera = nullptr;
                const lfCamera** cameras = nullptr;
                if (!model.empty() || !maker.empty()) {
                    cameras = db->FindCamerasExt(maker.empty() ? nullptr : maker.c_str(), model.empty() ? nullptr : model.c_str(), 0);
                    if (cameras) {
                        camera = cameras[0];
                        found.cameraFound = mlstr(camera->Maker) + " " + mlstr(camera->Model);
                        found.cameraCrop = camera->CropFactor;
                    }
                }
                std::string searched = lensName;
                const lfLens** lenses = nullptr;
                if (!searched.empty() || camera) {
                    lenses = db->FindLenses(camera, nullptr, searched.c_str(), 0);
                }
                // A fixed-lens camera (lower-case mount): a metadata lens name may be absent or
                // not the database's, so search the camera's lenses instead. A typed name is what
                // the user asked for and is never replaced by another lens.
                const bool fixedLens = camera && camera->Mount && std::islower((unsigned char)camera->Mount[0]);
                if (!lenses && fixedLens && lensTyped.empty()) {
                    searched.clear();
                    lenses = db->FindLenses(camera, nullptr, "", 0);
                }
                if (lenses) {
                    int index = 0;
                    if (searched.empty() && fixedLens) {
                        // darktable's choice: the shortest model name.
                        std::size_t shortest = SIZE_MAX;
                        for (int i = 0; lenses[i]; ++i) {
                            const std::size_t length = mlstr(lenses[i]->Model).size();
                            if (length < shortest) {
                                shortest = length;
                                index = i;
                            }
                        }
                    }
                    if (!searched.empty() || fixedLens) {
                        found.lens = LensfunRuntime::copyLens(*lenses[index]);
                        found.lensFound = mlstr(lenses[index]->Maker) + " " + mlstr(lenses[index]->Model);
                    }
                    lf_free(lenses);
                }
                if (cameras) {
                    lf_free(cameras);
                }
            }
            _foundKey = key;
            _found = found;
            _hasFound = true;
        }
    }
    result.cameraFound = found.cameraFound;
    result.lensFound = found.lensFound;
    result.lens = found.lens;

    KnobDoublePtr cropKnob = _cropFactor.lock();
    KnobDoublePtr focalKnob = _focalLength.lock();
    KnobDoublePtr apertureKnob = _aperture.lock();
    KnobDoublePtr distanceKnob = _distance.lock();
    const double cropTyped = cropKnob ? cropKnob->getValueAtTime(time, 0, view) : 0.;
    const double focalTyped = focalKnob ? focalKnob->getValueAtTime(time, 0, view) : 0.;
    const double apertureTyped = apertureKnob ? apertureKnob->getValueAtTime(time, 0, view) : 0.;
    const double distanceTyped = distanceKnob ? distanceKnob->getValueAtTime(time, 0, view) : 0.;

    if (cropTyped > 0.) {
        result.crop = (float)cropTyped;
        result.cropFrom = "knob";
    } else if (found.cameraCrop > 0.f) {
        result.crop = found.cameraCrop;
        result.cropFrom = "camera";
    }
    const double focalMetadata = metadataNumber(metadata, kExifMetadataFocalLength);
    if (focalTyped > 0.) {
        result.focal = (float)focalTyped;
        result.focalFrom = "knob";
    } else if (focalMetadata > 0.) {
        result.focal = (float)focalMetadata;
        result.focalFrom = "metadata";
    } else if (result.lens && (result.lens->MinFocal > 0.f)) {
        result.focal = result.lens->MinFocal;
        result.focalFrom = "lens";
    }
    const double apertureMetadata = metadataNumber(metadata, kExifMetadataFNumber);
    if (apertureTyped > 0.) {
        result.aperture = (float)apertureTyped;
        result.apertureFrom = "knob";
    } else if (apertureMetadata > 0.) {
        result.aperture = (float)apertureMetadata;
        result.apertureFrom = "metadata";
    } else if (result.lens && (result.lens->MinAperture > 0.f)) {
        result.aperture = result.lens->MinAperture;
        result.apertureFrom = "lens";
    }
    const double distanceMetadata = metadataNumber(metadata, kExifMetadataSubjectDistance);
    if (distanceTyped > 0.) {
        result.distance = (float)distanceTyped;
        result.distanceFrom = "knob";
    } else if (distanceMetadata > 0.) {
        result.distance = (float)distanceMetadata;
        result.distanceFrom = "metadata";
    } else {
        result.distance = 1000.f;
        result.distanceFrom = "default";
    }

    if (!found.error.empty()) {
        result.warning = found.error;
    } else if (!result.lens) {
        if (lensName.empty() && result.cameraQuery.empty()) {
            result.warning = tr("No camera or lens to correct: the Source has no lens metadata. Type the Lens and Camera.").toStdString();
        } else if (lensName.empty()) {
            result.warning = tr("No lens to correct: the Source has no exif/LensModel metadata and camera \"%1\" has no fixed lens "
                                "in the lensfun database. Type the Lens.")
                                 .arg(QString::fromUtf8(result.cameraQuery.c_str()))
                                 .toStdString();
        } else {
            result.warning = tr("Lens \"%1\" (camera \"%2\") is not in the lensfun database; the image passes through unchanged.")
                                 .arg(QString::fromUtf8(lensName.c_str()))
                                 .arg(QString::fromUtf8(result.cameraQuery.c_str()))
                                 .toStdString();
        }
    } else if (!(result.crop > 0.f)) {
        result.warning = tr("Camera \"%1\" is not in the lensfun database, so its crop factor is unknown; the image passes through "
                            "unchanged. Type the Camera or the Crop Factor.")
                             .arg(QString::fromUtf8(result.cameraQuery.c_str()))
                             .toStdString();
    } else if (!(result.focal > 0.f)) {
        result.warning = tr("The focal length of lens \"%1\" is unknown; the image passes through unchanged. Type the Focal Length.")
                             .arg(QString::fromUtf8(result.lensFound.c_str()))
                             .toStdString();
    }

    return result;
} // LensCorrect::lookup

std::string
LensCorrect::infoText(const Lookup& lookup,
                      const std::string& skipped)
{
    std::ostringstream ss;

    ss << "Camera: " << (lookup.cameraFound.empty() ? std::string("not found") : lookup.cameraFound);
    if (!lookup.cameraQuery.empty()) {
        ss << " (searched \"" << lookup.cameraQuery << "\")";
    }
    ss << "\nLens: " << (lookup.lensFound.empty() ? std::string("not found") : lookup.lensFound);
    if (!lookup.lensQuery.empty()) {
        ss << " (searched \"" << lookup.lensQuery << "\")";
    }
    const auto value = [&ss](const char* name, float v, const char* unit, const std::string& from) {
        ss << name;
        if (v > 0.f) {
            ss << formatNumber(v) << unit << " (" << from << ")";
        } else {
            ss << "unknown";
        }
    };
    value("\nCrop factor ", lookup.crop, "", lookup.cropFrom);
    value(", focal length ", lookup.focal, " mm", lookup.focalFrom);
    value(", aperture f/", lookup.aperture, "", lookup.apertureFrom);
    value(", distance ", lookup.distance, " m", lookup.distanceFrom);
    if (lookup.monochrome) {
        ss << "\nMonochrome: TCA is not corrected.";
    }
    if (!skipped.empty()) {
        ss << "\nNo calibration for this crop factor and focal length, so not corrected: " << skipped;
    }

    return ss.str();
}

void
LensCorrect::refreshInfo()
{
    KnobStringPtr info = _info.lock();
    if (!info) {
        return;
    }
    KnobChoicePtr method = _method.lock();
    if (method && (method->getValue() != 0)) {
        info->setValue(std::string());
        postWarning(std::string());

        return;
    }
    if (!getInput(kLensCorrectInputSource)) {
        info->setValue(std::string());
        postWarning(std::string());

        return;
    }
    const double time = getCurrentTime();
    Settings settings;
    readSettings(time, ViewIdx(0), &settings);
    const Model model = buildModel(time, ViewIdx(0), settings);
    info->setValue(infoText(lookup(time, ViewIdx(0)), model.skipped));
}

void
LensCorrect::postWarning(const std::string& warning)
{
    const NodePtr node = getNode();

    if (!node) {
        return;
    }
    std::string previous;
    {
        std::lock_guard<std::mutex> lock(_warningMutex);
        previous = _postedWarning;
        _postedWarning = warning;
    }
    QString current;
    int type = 0;
    node->getPersistentMessage(&current, &type, false);
    if (warning.empty()) {
        // Only our own warning is taken back: anything posted since has replaced it.
        if (!previous.empty() && (current == QString::fromUtf8(previous.c_str()))) {
            node->clearPersistentMessage(false);
        }

        return;
    }
    // A message that replaced this same warning is left up; an absent one was cleared by someone
    // who does not know the condition still holds.
    if ((current == QString::fromUtf8(warning.c_str())) || ((warning == previous) && !current.isEmpty())) {
        return;
    }
    setPersistentMessage(eMessageTypeWarning, warning);
}

void
LensCorrect::readSettings(double time,
                          ViewIdx view,
                          Settings* s) const
{
    if (KnobChoicePtr k = _method.lock()) {
        s->lensfun = (k->getValueAtTime(time, 0, view) == 0);
    }
    if (KnobChoicePtr k = _mode.lock()) {
        s->reverse = (k->getValueAtTime(time, 0, view) == 1);
    }
    if (KnobBoolPtr k = _correctDistortion.lock()) {
        s->distortion = k->getValueAtTime(time, 0, view);
    }
    if (KnobBoolPtr k = _correctTCA.lock()) {
        s->tca = k->getValueAtTime(time, 0, view);
    }
    if (KnobBoolPtr k = _correctVignetting.lock()) {
        s->vignetting = k->getValueAtTime(time, 0, view);
    }
    if (KnobChoicePtr k = _targetGeometry.lock()) {
        s->targetGeometry = k->getValueAtTime(time, 0, view);
    }
    if (KnobBoolPtr k = _autoScale.lock()) {
        s->autoScale = k->getValueAtTime(time, 0, view);
    }
    if (KnobDoublePtr k = _scale.lock()) {
        s->scale = k->getValueAtTime(time, 0, view);
    }
    if (KnobBoolPtr k = _tcaOverride.lock()) {
        s->tcaOverride = k->getValueAtTime(time, 0, view);
    }
    if (KnobDoublePtr k = _tcaRed.lock()) {
        s->tcaRed = k->getValueAtTime(time, 0, view);
    }
    if (KnobDoublePtr k = _tcaBlue.lock()) {
        s->tcaBlue = k->getValueAtTime(time, 0, view);
    }
    if (KnobDoublePtr k = _vignetteStrength.lock()) {
        s->vignetteStrength = k->getValueAtTime(time, 0, view);
    }
    if (KnobDoublePtr k = _vignetteRadius.lock()) {
        s->vignetteRadius = k->getValueAtTime(time, 0, view);
    }
    if (KnobDoublePtr k = _vignetteSteepness.lock()) {
        s->vignetteSteepness = k->getValueAtTime(time, 0, view);
    }
    if (KnobBoolPtr k = _showVignetteMask.lock()) {
        s->showVignetteMask = k->getValueAtTime(time, 0, view);
    }
    s->filter = _filterKnobs.read(time, view);
    if (KnobBoolPtr k = _clamp.lock()) {
        s->clamp = k->getValueAtTime(time, 0, view);
    }
    s->edgeMode = resolvedEdgeMode(time, view);
} // LensCorrect::readSettings

OverlayPointMap::PreparedLegConstPtr
LensCorrect::prepareOverlayMap(double time,
                               ViewIdx view,
                               int inputNb)
{
    if ((inputNb != kLensCorrectInputSource) || !getInput(kLensCorrectInputSource) || (getMixValue(time, view) == 0.)) {
        return OverlayPointMap::identityLeg();
    }
    Settings settings;
    readSettings(time, view, &settings);
    const Model model = buildModel(time, view, settings);
    if (!model.profile.movesPixels() || model.format.isNull()) {
        return OverlayPointMap::identityLeg();
    }
    const NodeMetadataConstPtr metadata = getMetadata(time, view);
    const double par = metadata ? metadata->getPixelAspectRatio(kLensCorrectInputSource) : 1.;
    const double x1 = model.format.x1;
    const double y2 = model.format.y2;
    const LensCorrectProfile::Profile profile = model.profile;
    OverlayPointMap::InvertOptions options;
    // Lensfun maps in single precision.
    options.tolerance = 1e-3;
    options.seedRegion = RectD(model.format.x1 * par, model.format.y1, model.format.x2 * par, model.format.y2);
    options.seedStep = std::max(options.seedRegion.width(), options.seedRegion.height()) / 16.;

    return OverlayPointMap::makePreparedLeg([profile, par, x1, y2, options](OverlayPointMap::Direction direction,
                                                                            const Point& in,
                                                                            Point* out) {
        const OverlayPointMap::PointFn toSource = [&](const Point& p, Point* s) {
            const float xu = (float)(p.x / par - x1 - 0.5);
            const float yu = (float)(y2 - 0.5 - p.y);
            float lf[6];
            profile.map(xu, yu, lf);
            if (!LensCorrectProfile::answered(lf[2], lf[3])) {
                return OverlayPointMap::eUnmappable;
            }
            s->x = (lf[2] + x1 + 0.5) * par;
            s->y = y2 - 0.5 - lf[3];

            return OverlayPointMap::eMapped;
        };
        if (direction == OverlayPointMap::eDirectionInverse) {
            return toSource(in, out);
        }

        return OverlayPointMap::invertNumerically(toSource, in, *out, out, options);
    });
} // LensCorrect::prepareOverlayMap

OverlayPointMap::Kind
LensCorrect::overlayMapKind(double time,
                            ViewIdx view)
{
    if (!getInput(kLensCorrectInputSource) || (getMixValue(time, view) == 0.)) {
        return OverlayPointMap::eKindNone;
    }
    Settings settings;
    readSettings(time, view, &settings);

    return buildModel(time, view, settings).profile.movesPixels() ? OverlayPointMap::eKindNonLinear : OverlayPointMap::eKindNone;
}

LensCorrect::Model
LensCorrect::buildModel(double time,
                        ViewIdx view,
                        const Settings& settings)
{
    Model model;
    EffectInstancePtr source = getInput(kLensCorrectInputSource);

    if (!source) {
        return model;
    }
    model.vignetteStrength = (float)settings.vignetteStrength;
    model.vignetteRadius = (float)settings.vignetteRadius;
    model.vignetteSteepness = (float)settings.vignetteSteepness;
    model.showVignetteMask = settings.showVignetteMask;

    NodeMetadataConstPtr sourceMetadata = source->getRenderMetadata(time, view);
    if (sourceMetadata) {
        model.format = sourceMetadata->getOutputFormat();
    }
    if (!settings.lensfun) {
        postWarning(std::string());

        return model;
    }
    const Lookup found = lookup(time, view);
    if (!found.warning.empty() || !found.lens) {
        postWarning(found.warning);

        return model;
    }
    LensCorrectProfile::Request request;
    // The size only scales the model; route() asks before the format is known.
    request.width = model.format.isNull() ? 3000 : model.format.width();
    request.height = model.format.isNull() ? 2000 : model.format.height();
    request.focal = found.focal;
    request.crop = found.crop;
    request.aperture = found.aperture;
    request.distance = found.distance;
    request.reverse = settings.reverse;
    request.distortion = settings.distortion;
    request.tca = settings.tca && !found.monochrome;
    request.vignetting = settings.vignetting;
    request.targetGeometry = settings.targetGeometry;
    request.scale = settings.autoScale ? 0.f : (float)settings.scale;
    request.tcaOverride = settings.tcaOverride;
    request.tcaRed = (float)settings.tcaRed;
    request.tcaBlue = (float)settings.tcaBlue;
    model.profile = LensCorrectProfile::build(*found.lens, request);
    model.lens = found.lens;
    model.request = request;

    QStringList enabled, skipped;
    if (request.distortion) {
        enabled << tr("distortion");
        if (!model.profile.hasDistortion()) {
            skipped << tr("distortion");
        }
    }
    if (request.tca) {
        enabled << tr("TCA");
        if (model.profile.tca == LensCorrectProfile::TcaOp::None) {
            skipped << tr("TCA");
        }
    }
    if (request.vignetting) {
        enabled << tr("vignetting");
        if (!model.profile.hasVignetting()) {
            skipped << tr("vignetting");
        }
    }
    model.skipped = skipped.join(QString::fromUtf8(", ")).toStdString();
    const bool anyEnabled = request.distortion || request.tca || request.vignetting;
    if (anyEnabled && (skipped.size() == enabled.size()) && !model.profile.movesPixels() && !model.profile.hasVignetting()) {
        postWarning(tr("Lens \"%1\" has no %2 calibration usable at crop factor %3 and focal length %4 mm; the image passes through unchanged.")
                        .arg(QString::fromUtf8(found.lensFound.c_str()))
                        .arg(enabled.join(QString::fromUtf8(", ")))
                        .arg(QString::fromUtf8(formatNumber(found.crop).c_str()))
                        .arg(QString::fromUtf8(formatNumber(found.focal).c_str()))
                        .toStdString());
    } else {
        postWarning(std::string());
    }

    return model;
} // LensCorrect::buildModel

Route
LensCorrect::route(double time,
                   ViewIdx view)
{
    if (!getInput(kLensCorrectInputSource)) {
        return Route::black();
    }
    Settings settings;
    readSettings(time, view, &settings);
    if (!buildModel(time, view, settings).active()) {
        return Route::input(kLensCorrectInputSource, time);
    }

    return Route::none();
}

StatusEnum
LensCorrect::getRegionOfDefinition(U64 hash,
                                   double time,
                                   const RenderScale& scale,
                                   ViewIdx view,
                                   RectD* rod)
{
    const StatusEnum status = StagedImageEffect::getRegionOfDefinition(hash, time, scale, view, rod);
    if ((status != eStatusOK) || rod->isNull() || !getInput(kLensCorrectInputSource)) {
        return status;
    }
    Settings settings;
    readSettings(time, view, &settings);
    const Model model = buildModel(time, view, settings);
    if (!model.profile.movesPixels() || !model.lens || model.format.isNull()) {
        return status;
    }
    const RectD sourceRoD = *rod;
    const NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    const double par = metadata ? metadata->getPixelAspectRatio(kLensCorrectInputSource) : 1.;

    // Everything below is in full-resolution pixels, whatever the render scale: the model covers the
    // format at scale 1, and a region of definition is canonical. See PixelMapper for the lensfun
    // coordinates. A filter fades black in over one more Source pixel past the edge.
    const double fade = (settings.edgeMode == EdgeMode::Black) ? 1. : 0.;
    const double originX = model.format.x1 + 0.5;
    const double originY = model.format.y2 - 0.5;
    const LensCorrectProfile::MappedBox lensfunBox = LensCorrectProfile::outputBox(*model.lens, model.request,
                                                                                   sourceRoD.x1 / par - fade - originX, originY - sourceRoD.y2 - fade,
                                                                                   sourceRoD.x2 / par + fade - originX, originY - sourceRoD.y1 + fade);
    if (!lensfunBox.any) {
        return status;
    }
    const double margin = 2.;
    RectD box((lensfunBox.x1 + originX - margin) * par, originY - lensfunBox.y2 - margin,
              (lensfunBox.x2 + originX + margin) * par, originY - lensfunBox.y1 + margin);
    if (!lensfunBox.complete) {
        // Part of the Source edge has no image, so the Source reaches past the output format.
        box.merge(RectD(model.format.x1 * par, model.format.y1, model.format.x2 * par, model.format.y2));
    }
    // Clamped edge pixels fill the Source's own area however far inside it the image lands, and a
    // mask or a partial mix shows the Source itself.
    if ((settings.edgeMode != EdgeMode::Black) || isMaskApplied() || (getMixValue(time, view) != 1.)) {
        box.merge(sourceRoD);
    }
    *rod = box;

    return status;
} // LensCorrect::getRegionOfDefinition

namespace {
// Maps output pixels at the render scale to Source pixels at the render scale through the profile.
// Lensfun's pixels have their centres on integers and y down, over the Source format at scale 1.
struct PixelMapper {
    const LensCorrectProfile::Profile* profile;
    double scaleX;
    double scaleY;
    double x1;
    double y2;

    void lensfunAt(int px,
                   int py,
                   float* xu,
                   float* yu) const
    {
        *xu = (float)((px + 0.5) / scaleX - x1 - 0.5);
        *yu = (float)(y2 - 0.5 - (py + 0.5) / scaleY);
    }

    // Per channel (red, green, blue) the lensfun source position (lf) and the Source pixel
    // coordinates at the render scale (s), both as x, y pairs, NaN where the model has no
    // solution: such a pixel is black whatever the edge mode, as in LensDistortion.
    void map(int px,
             int py,
             float lf[6],
             float s[6]) const
    {
        float xu, yu;
        lensfunAt(px, py, &xu, &yu);
        profile->map(xu, yu, lf);
        for (int c = 0; c < 3; ++c) {
            if (!LensCorrectProfile::answered(lf[2 * c], lf[2 * c + 1])) {
                lf[2 * c] = lf[2 * c + 1] = std::numeric_limits<float>::quiet_NaN();
                s[2 * c] = s[2 * c + 1] = std::numeric_limits<float>::quiet_NaN();
                continue;
            }
            s[2 * c] = (float)((lf[2 * c] + x1 + 0.5) * scaleX);
            s[2 * c + 1] = (float)((y2 - 0.5 - lf[2 * c + 1]) * scaleY);
        }
    }
};

// A window past this many pixels, with its ring, asks for the whole Source instead of being mapped here.
const std::int64_t kMaxBoundedPixels = (std::int64_t)1 << 27;

// Pixel coordinates are only bounded within this magnitude, short of the Resampler's 2^30 saturation.
const double kMaxPixelCoord = 536870912.;

// The Resampler saturates finite positions here before it builds a footprint.
const double kResamplerCoordLimit = 1073741824.;

// The pixels of canonical r, as PassExec::toPixelEnclosing() gives them; false when a side lies past
// kMaxPixelCoord or is not finite.
bool
checkedPixelEnclosing(const RectD& r,
                      const RenderScale& scale,
                      double par,
                      RectI* out)
{
    if ((r.x2 <= r.x1) || (r.y2 <= r.y1)) {
        *out = RectI();

        return true;
    }
    const OfxPointD s = scale.toOfxPointD();
    const double x1 = std::floor(r.x1 * s.x / par);
    const double y1 = std::floor(r.y1 * s.y);
    const double x2 = std::ceil(r.x2 * s.x / par);
    const double y2 = std::ceil(r.y2 * s.y);
    for (const double v : { x1, y1, x2, y2 }) {
        if (!(std::fabs(v) <= kMaxPixelCoord)) {
            return false;
        }
    }
    *out = RectI((int)x1, (int)y1, (int)x2, (int)y2);

    return true;
}

// Inclusive first and last pixels along each axis; an infinite side is unbounded.
struct PixelSpan {
    double x1;
    double y1;
    double x2;
    double y2;
};

// The Source's pixels from its canonical RoD; a side past kMaxPixelCoord on its own side counts as
// unbounded. False when the RoD lies wholly beyond that range.
bool
sourcePixelSpan(const RectD& rod,
                const RenderScale& scale,
                double par,
                PixelSpan* out)
{
    const double inf = std::numeric_limits<double>::infinity();
    const OfxPointD s = scale.toOfxPointD();
    const double lo[2] = { rod.x1 * s.x / par, rod.y1 * s.y };
    const double hi[2] = { rod.x2 * s.x / par, rod.y2 * s.y };
    double first[2], last[2];
    for (int a = 0; a < 2; ++a) {
        if (std::isnan(lo[a]) || std::isnan(hi[a]) || (lo[a] >= kMaxPixelCoord) || (hi[a] <= -kMaxPixelCoord)) {
            return false;
        }
        first[a] = (lo[a] <= -kMaxPixelCoord) ? -inf : std::floor(lo[a]);
        last[a] = (hi[a] >= kMaxPixelCoord) ? inf : std::ceil(hi[a]) - 1.;
        if (last[a] < first[a]) {
            return false;
        }
    }
    *out = PixelSpan { first[0], first[1], last[0], last[1] };

    return true;
}

/*
 * The Source pixels a render of output pixels `window` reads, at the render scale: empty when it
 * reads none. False when the window is too large to map pixel by pixel or a read lies beyond
 * kMaxPixelCoord, where the caller asks for the whole Source.
 *
 * Every output pixel is mapped through the PixelMapper the render uses, with the one-pixel ring its
 * Jacobians take, and Resampler::coordJacobians() turns the green positions into the Jacobians the
 * render passes on, so each footprint is built from the very values the render samples with. Around
 * each finite red, green and blue position the footprint holds every tap of the knob's filter
 * widened by kernelScale(), a box's integration rectangle, and the nearest pixel a draft render's
 * impulse reads. Non-finite positions read nothing, as in resampleRowFromCoords(). Under
 * EdgeMode::Black, taps past the Source read 0, so a footprint counts only where it overlaps the
 * Source; under Stretch the Resampler clamps taps onto the Source's edge, so the footprint is moved
 * onto it. An unbounded side of the Source neither clips nor moves anything.
 */
bool
sourceReads(const PixelMapper& mapper,
            const RectI& window,
            const Resampler::FilterSpec& filter,
            EdgeMode edgeMode,
            const PixelSpan& sourceSpan,
            RectI* reads)
{
    *reads = RectI();
    if (window.isNull()) {
        return true;
    }
    const std::int64_t wide = (std::int64_t)window.width() + 2;
    if (wide * ((std::int64_t)window.height() + 2) > kMaxBoundedPixels) {
        return false;
    }
    const int n = (int)wide;
    const bool impulse = (filter.filter == Resampler::eFilterImpulse);
    const bool box = (filter.filter == Resampler::eFilterBox);
    const double radius = filter.radius();
    const double inf = std::numeric_limits<double>::infinity();

    std::mutex mutex;
    PixelSpan all { inf, inf, -inf, -inf };
    forEachRowBand(window, kMinParallelRowBandArea, [&](int bandY1, int bandY2) {
        struct Row {
            std::vector<float> s;
            std::vector<float> greenX;
            std::vector<float> greenY;
        };
        const auto mapRow = [&](int y, Row* row) {
            row->s.resize((std::size_t)6 * n);
            row->greenX.resize(n);
            row->greenY.resize(n);
            for (int i = 0; i < n; ++i) {
                float lf[6];
                float* s = &row->s[(std::size_t)6 * i];
                mapper.map(window.x1 - 1 + i, y, lf, s);
                row->greenX[i] = s[2];
                row->greenY[i] = s[3];
            }
        };
        Row prev, cur, next;
        mapRow(bandY1 - 1, &prev);
        mapRow(bandY1, &cur);
        std::vector<float> jacobian((std::size_t)4 * n, 0.f);
        PixelSpan band { inf, inf, -inf, -inf };
        for (int y = bandY1; y < bandY2; ++y) {
            mapRow(y + 1, &next);
            if (!impulse) {
                Resampler::coordJacobians(&prev.greenX[0], &cur.greenX[0], &next.greenX[0], &prev.greenY[0], &cur.greenY[0], &next.greenY[0], n, &jacobian[0]);
            }
            for (int i = 1; i + 1 < n; ++i) {
                double reachX = 0.;
                double reachY = 0.;
                if (!impulse) {
                    const float* J = &jacobian[(std::size_t)4 * i];
                    // A box integrates over the back-transformed pixel's bounding box instead of
                    // widening a kernel.
                    reachX = box ? 0.5 * (std::fabs(J[0]) + std::fabs(J[1])) : radius * Resampler::kernelScale(J[0], J[1]);
                    reachY = box ? 0.5 * (std::fabs(J[2]) + std::fabs(J[3])) : radius * Resampler::kernelScale(J[2], J[3]);
                }
                for (int c = 0; c < 3; ++c) {
                    const double sx = cur.s[(std::size_t)6 * i + 2 * c];
                    const double sy = cur.s[(std::size_t)6 * i + 2 * c + 1];
                    if (!std::isfinite(sx) || !std::isfinite(sy)) {
                        continue;
                    }
                    const double fx = std::max(-kResamplerCoordLimit, std::min(sx, kResamplerCoordLimit));
                    const double fy = std::max(-kResamplerCoordLimit, std::min(sy, kResamplerCoordLimit));
                    // The GPU maps in float with approximate trigonometry, so its positions stray
                    // from these by a little, more far out. The slack also keeps the Source's own
                    // pixels within half a pixel of the position, which decide whether the
                    // Resampler treats it as inside and supersamples.
                    const double slack = 2. + 1e-4 * std::max(std::fabs(fx), std::fabs(fy));
                    // Taps lie in (p - 0.5 - reach, p - 0.5 + reach), a wide footprint's bilinear
                    // reads one past that, and a box spans p +- reach.
                    double x1 = std::floor(fx - 0.5 - reachX - slack);
                    double x2 = std::floor(fx + reachX + slack) + 1.;
                    double y1 = std::floor(fy - 0.5 - reachY - slack);
                    double y2 = std::floor(fy + reachY + slack) + 1.;
                    if (edgeMode == EdgeMode::Black) {
                        x1 = std::max(x1, sourceSpan.x1);
                        x2 = std::min(x2, sourceSpan.x2);
                        y1 = std::max(y1, sourceSpan.y1);
                        y2 = std::min(y2, sourceSpan.y2);
                        if ((x1 > x2) || (y1 > y2)) {
                            continue;
                        }
                    } else {
                        x1 = std::min(std::max(x1, sourceSpan.x1), sourceSpan.x2);
                        x2 = std::min(std::max(x2, sourceSpan.x1), sourceSpan.x2);
                        y1 = std::min(std::max(y1, sourceSpan.y1), sourceSpan.y2);
                        y2 = std::min(std::max(y2, sourceSpan.y1), sourceSpan.y2);
                    }
                    band.x1 = std::min(band.x1, x1);
                    band.y1 = std::min(band.y1, y1);
                    band.x2 = std::max(band.x2, x2);
                    band.y2 = std::max(band.y2, y2);
                }
            }
            std::swap(prev, cur);
            std::swap(cur, next);
        }
        std::lock_guard<std::mutex> lock(mutex);
        all.x1 = std::min(all.x1, band.x1);
        all.y1 = std::min(all.y1, band.y1);
        all.x2 = std::max(all.x2, band.x2);
        all.y2 = std::max(all.y2, band.y2);
    });

    if ((all.x1 > all.x2) || (all.y1 > all.y2)) {
        return true;
    }
    for (const double v : { all.x1, all.y1, all.x2, all.y2 }) {
        if (!(std::fabs(v) <= kMaxPixelCoord)) {
            return false;
        }
    }
    *reads = RectI((int)all.x1, (int)all.y1, (int)all.x2 + 1, (int)all.y2 + 1);

    return true;
} // sourceReads
} // namespace

void
LensCorrect::getRegionsOfInterest(double time,
                                  const RenderScale& scale,
                                  const RectD& outputRoD,
                                  const RectD& renderWindow,
                                  ViewIdx view,
                                  RoIMap* ret)
{
    StagedImageEffect::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);

    EffectInstancePtr source = getInput(kLensCorrectInputSource);
    if (!source) {
        return;
    }
    // The mask and mix, and a pass-through of unprocessed channels, read the Source under the window.
    RectD sourceRoI = renderWindow;
    RectD sourceRoD;
    bool isProjectFormat = false;
    const RenderScale inputScale = source->supportsRenderScale() ? scale : RenderScale::identity;
    if ((source->getRegionOfDefinition_public(source->getRenderHash(), time, inputScale, view, &sourceRoD, &isProjectFormat) == eStatusFailed) || sourceRoD.isNull()) {
        (*ret)[source] = sourceRoI;

        return;
    }
    const RectD wholeSource = RectD(std::min(sourceRoD.x1, renderWindow.x1), std::min(sourceRoD.y1, renderWindow.y1),
                                    std::max(sourceRoD.x2, renderWindow.x2), std::max(sourceRoD.y2, renderWindow.y2));
    NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    NodeMetadataConstPtr sourceMetadata = source->getRenderMetadata(time, view);
    if (!metadata || !sourceMetadata) {
        (*ret)[source] = wholeSource;

        return;
    }

    Settings settings;
    readSettings(time, view, &settings);
    const Model model = buildModel(time, view, settings);
    if (model.format.isNull()) {
        (*ret)[source] = sourceRoI;

        return;
    }
    PixelMapper mapper;
    mapper.profile = &model.profile;
    mapper.scaleX = scale.toOfxPointD().x;
    mapper.scaleY = scale.toOfxPointD().y;
    mapper.x1 = model.format.x1;
    mapper.y2 = model.format.y2;

    const double sourcePar = sourceMetadata->getPixelAspectRatio(-1);
    RectI windowPixels;
    PixelSpan sourceSpan;
    RectI reads;
    // A draft render's impulse reads the nearest pixel, which every footprint holds.
    if (!checkedPixelEnclosing(renderWindow, scale, metadata->getPixelAspectRatio(-1), &windowPixels) || !sourcePixelSpan(sourceRoD, scale, sourcePar, &sourceSpan) || !sourceReads(mapper, windowPixels, settings.filter, settings.edgeMode, sourceSpan, &reads)) {
        (*ret)[source] = wholeSource;

        return;
    }
    if (!reads.isNull()) {
        sourceRoI.merge(PassExec::toCanonical(reads, scale, sourcePar));
    }
    (*ret)[source] = sourceRoI;
} // LensCorrect::getRegionsOfInterest

bool
LensCorrect::isOpIdentity(double /*time*/,
                          const RenderScale& /*scale*/,
                          const RectI& /*roi*/,
                          ViewIdx /*view*/)
{
    return false;
}

StatusEnum
LensCorrect::renderOp(const RenderActionArgs& args,
                      const StagePlan& plan)
{
    Settings settings;
    readSettings(args.time, args.view, &settings);
    if (args.draftMode) {
        settings.filter = Resampler::eFilterImpulse;
    }
    const bool jacobians = (settings.filter.filter != Resampler::eFilterImpulse);
    const Model model = buildModel(args.time, args.view, settings);
    const LensCorrectProfile::Profile& profile = model.profile;
    const bool moves = profile.movesPixels();
    const bool tca = (profile.tca != LensCorrectProfile::TcaOp::None);

    PixelMapper mapper;
    mapper.profile = &profile;
    mapper.scaleX = args.mappedScale.toOfxPointD().x;
    mapper.scaleY = args.mappedScale.toOfxPointD().y;
    mapper.x1 = model.format.x1;
    mapper.y2 = model.format.y2;
    // darktable's manual vignette radius: from the image centre, 1 at the corners.
    const float w2 = 0.5f * (float)model.format.width();
    const float h2 = 0.5f * (float)model.format.height();
    const float invMaxR = (w2 > 0.f && h2 > 0.f) ? 1.f / std::hypot(w2, h2) : 0.f;

    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        if (!it->second) {
            continue;
        }
        const int nComps = (int)it->second->getComponentsCount();

        ImagePtr src;
        ImageLayerDesc sourceLayer;
        if (!model.format.isNull() && resolveInputPlaneForRender(kLensCorrectInputSource, args.time, args.view, &sourceLayer, NULL)) {
            RectI sourceRoI;
            src = getImage(kLensCorrectInputSource, args.time, args.mappedScale, args.view, NULL, &sourceLayer, true /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &sourceRoI);
        }
        if (src && !PassExec::isFloatImage(src)) {
            return eStatusFailed;
        }

        RectI srcBounds;
        std::shared_ptr<Image::ReadAccess> srcAccess;
        std::vector<float> converted;
        Resampler::SourceImage source((const float*)0, RectI(), nComps);
        if (src) {
            srcBounds = src->getBounds();
            const int srcNComps = (int)src->getComponentsCount();
            srcAccess = std::make_shared<Image::ReadAccess>(src.get());
            if (!srcBounds.isNull() && (srcNComps == nComps)) {
                source = Resampler::SourceImage((const float*)srcAccess->pixelAt(srcBounds.x1, srcBounds.y1), srcBounds, nComps);
            } else if (!srcBounds.isNull()) {
                const int width = srcBounds.width();
                converted.resize((std::size_t)width * srcBounds.height() * nComps);
                for (int y = srcBounds.y1; y < srcBounds.y2; ++y) {
                    PassExec::readSourceRow(src.get(), srcAccess.get(), srcBounds, srcNComps, srcBounds.x1, y, width, nComps, &converted[(std::size_t)(y - srcBounds.y1) * width * nComps]);
                }
                source = Resampler::SourceImage(&converted[0], srcBounds, nComps);
            }
        }
        const bool sampled = src && !srcBounds.isNull();
        // Lensfun leaves alpha alone, and a one- or two-channel image has no colour to scale.
        const int colourChannels = (nComps >= 3) ? 3 : 0;
        const int alphaChannel = (nComps == 4) ? 3 : ((nComps == 1) ? 0 : -1);

        const auto row = [&](const RowIO& io) {
            const int n = io.width;
            std::vector<float> out((std::size_t)n * io.nComps, 0.f);
            if (sampled) {
                // Rows y - 1, y and y + 1, one pixel wider on each side, for the Jacobians; only
                // row y needs the red and blue positions.
                const int wide = n + 2;
                std::vector<float> lf((std::size_t)6 * wide);
                std::vector<float> sxc[3], syc[3];
                for (int c = 0; c < 3; ++c) {
                    sxc[c].resize(wide);
                    syc[c].resize(wide);
                }
                for (int i = 0; i < wide; ++i) {
                    float s[6];
                    mapper.map(io.x0 - 1 + i, io.y, &lf[(std::size_t)6 * i], s);
                    for (int c = 0; c < 3; ++c) {
                        sxc[c][i] = s[2 * c];
                        syc[c][i] = s[2 * c + 1];
                    }
                }
                std::vector<float> jacobian;
                if (jacobians && moves) {
                    std::vector<float> sxPrev(wide), syPrev(wide), sxNext(wide), syNext(wide);
                    for (int i = 0; i < wide; ++i) {
                        float l[6], s[6];
                        mapper.map(io.x0 - 1 + i, io.y - 1, l, s);
                        sxPrev[i] = s[2];
                        syPrev[i] = s[3];
                        mapper.map(io.x0 - 1 + i, io.y + 1, l, s);
                        sxNext[i] = s[2];
                        syNext[i] = s[3];
                    }
                    std::vector<float> wideJacobian((std::size_t)4 * wide);
                    Resampler::coordJacobians(&sxPrev[0], &sxc[1][0], &sxNext[0], &syPrev[0], &syc[1][0], &syNext[0], wide, &wideJacobian[0]);
                    jacobian.assign(wideJacobian.begin() + 4, wideJacobian.end() - 4);
                }
                const float* J = jacobian.empty() ? 0 : &jacobian[0];
                // Green's positions carry alpha and, without TCA, every channel.
                std::vector<float> green((std::size_t)n * io.nComps);
                Resampler::resampleRowFromCoords(source, &sxc[1][1], &syc[1][1], J, n, settings.filter, settings.clamp, settings.edgeMode,
                                                 Resampler::eWrapNone, Resampler::eWrapNone, &green[0], io.nComps);
                out = green;
                if (tca && colourChannels) {
                    std::vector<float> other((std::size_t)n * io.nComps);
                    for (int c = 0; c < 3; c += 2) {
                        Resampler::resampleRowFromCoords(source, &sxc[c][1], &syc[c][1], J, n, settings.filter, settings.clamp, settings.edgeMode,
                                                         Resampler::eWrapNone, Resampler::eWrapNone, &other[0], io.nComps);
                        for (int i = 0; i < n; ++i) {
                            out[(std::size_t)i * io.nComps + c] = other[(std::size_t)i * io.nComps + c];
                        }
                    }
                }
                // The gains: lensfun's vignetting at the Source position when correcting (darktable
                // applies it to the input) and at the output pixel when distorting (to the output);
                // the manual vignette at the Source position, as darktable applies it to the input.
                const bool lensfunGain = profile.hasVignetting();
                const bool manual = model.manualVignette();
                if (lensfunGain || manual) {
                    for (int i = 0; i < n; ++i) {
                        float* pixel = &out[(std::size_t)i * io.nComps];
                        const float* l = &lf[(std::size_t)6 * (i + 1)];
                        float xu = 0.f, yu = 0.f;
                        mapper.lensfunAt(io.x0 + i, io.y, &xu, &yu);
                        for (int c = 0; c < colourChannels; ++c) {
                            const float sx = l[2 * c];
                            const float sy = l[2 * c + 1];
                            if (!std::isfinite(sx) || !std::isfinite(sy)) {
                                pixel[c] = 0.f;
                                continue;
                            }
                            float gain = 1.f;
                            if (lensfunGain) {
                                gain *= settings.reverse ? profile.vignettingGain(xu, yu) : profile.vignettingGain(sx, sy);
                            }
                            if (manual) {
                                gain *= 1.f + manualVignette(model.vignetteStrength, model.vignetteRadius, model.vignetteSteepness, std::hypot(sx - w2, sy - h2) * invMaxR);
                            }
                            pixel[c] *= gain;
                        }
                        if (model.showVignetteMask && (alphaChannel >= 0)) {
                            const float sx = l[2];
                            const float sy = l[3];
                            pixel[alphaChannel] = (std::isfinite(sx) && std::isfinite(sy)) ? manualVignette(model.vignetteStrength, model.vignetteRadius, model.vignetteSteepness,
                                                                                                            std::hypot(sx - w2, sy - h2) * invMaxR)
                                                                                           : 0.f;
                        }
                    }
                }
            }
            for (int c = 0; c < io.nComps; ++c) {
                if (!io.channels[pixelKernelChannelBit(io.nComps, c)]) {
                    continue;
                }
                for (int i = 0; i < n; ++i) {
                    io.dst[(std::size_t)i * io.nComps + c] = out[(std::size_t)i * io.nComps + c];
                }
            }
        };

        EffectInstance::RenderActionArgs planeArgs = args;
        planeArgs.outputLayers.clear();
        planeArgs.outputLayers.push_back(*it);
        const StatusEnum status = runStagesCpu(*this, plan, planeArgs, StageRowFn(row));
        if (status != eStatusOK) {
            return status;
        }
    }

    return eStatusOK;
} // LensCorrect::renderOp

namespace {
// The parameter block of Engine/Gpu/Kernels/lenscorrect.slang, word for word.
struct LensCorrectGpuParams {
    uint32_t filter = 0;
    uint32_t flags = 0;
    uint32_t nCoordSteps = 0;
    uint32_t tca = 0;
    float scaleX = 1.f;
    float scaleY = 1.f;
    float formatX1 = 0.f;
    float formatY2 = 0.f;
    float normScale = 1.f;
    float normUnScale = 1.f;
    float centerX = 0.f;
    float centerY = 0.f;
    uint32_t vignetting = 0;
    float vignetteStrength = 0.f;
    float vignetteRadius = 0.5f;
    float vignetteSteepness = 0.5f;
    float w2 = 0.f;
    float h2 = 0.f;
    float invMaxR = 0.f;
    uint32_t pad0 = 0;
    float tcaTerms[12] = {};
    float vignettingTerms[4] = {};
    // Per coordinate step: the op, then its five terms.
    uint32_t coord[LensCorrectProfile::kMaxCoordSteps * 6] = {};
    int32_t lobes = 4;
    float bicubicB = 1.f / 3.f;
    float bicubicC = 1.f / 3.f;
};

static_assert(offsetof(LensCorrectGpuParams, tcaTerms) == 20 * 4, "lenscorrect.slang reads the TCA terms from word 20");
static_assert(offsetof(LensCorrectGpuParams, vignettingTerms) == 32 * 4, "lenscorrect.slang reads the vignetting terms from word 32");
static_assert(offsetof(LensCorrectGpuParams, coord) == 36 * 4, "lenscorrect.slang reads the steps from word 36");
static_assert(offsetof(LensCorrectGpuParams, lobes) == 60 * 4, "lenscorrect.slang reads lobes, B and C from word 60");
static_assert(sizeof(LensCorrectGpuParams) == 63 * 4, "lenscorrect.slang reads 63 words");

const uint32_t kLensCorrectGpuClamp = 1;
const uint32_t kLensCorrectGpuEdgeBlack = 2;
const uint32_t kLensCorrectGpuJacobian = 4;
const uint32_t kLensCorrectGpuSample = 8;
const uint32_t kLensCorrectGpuReverse = 16;
const uint32_t kLensCorrectGpuManualVignette = 32;
const uint32_t kLensCorrectGpuVignetteMask = 64;

uint32_t
floatBits(float f)
{
    uint32_t u;

    std::memcpy(&u, &f, sizeof(u));

    return u;
}
} // namespace

bool
LensCorrect::canRenderOpOnGpu(const GpuQuery& query) const
{
#ifdef NATRON_HAVE_GPU
    return (query.bitDepth == eImageBitDepthFloat) && canRunStagesGpu(resolveGpuPlan(query), query);
#else
    Q_UNUSED(query);

    return false;
#endif
}

bool
LensCorrect::getOpGpuInputLayer(int inputNb,
                                const ImageLayerDesc& plane,
                                double time,
                                ViewIdx view,
                                ImageLayerDesc* layer) const
{
    stageGpuInputLayer(*this, inputNb, plane, time, view, layer);

    return true;
}

RectI
LensCorrect::getOpGpuInputRoI(int inputNb,
                              double time,
                              ViewIdx view,
                              const RectI& outputRect,
                              const RenderScale& scale) const
{
    if (inputNb == kLensCorrectInputSource) {
        return resampleGpuSourceRoI(*this, inputNb, time, view, outputRect, scale);
    }

    return StagedImageEffect::getOpGpuInputRoI(inputNb, time, view, outputRect, scale);
}

StatusEnum
LensCorrect::renderOpGpu(const GpuRenderArgs& args)
{
#ifdef NATRON_HAVE_GPU
    const GpuQuery& query = args.query;
    if (!canRenderOpOnGpu(query)) {
        return eStatusFailed;
    }
    Settings settings;
    readSettings(query.time, query.view, &settings);
    if (query.draftMode) {
        settings.filter = Resampler::eFilterImpulse;
    }
    const Model model = buildModel(query.time, query.view, settings);
    const LensCorrectProfile::Profile& profile = model.profile;

    LensCorrectGpuParams params;
    const Resampler::FilterSpec spec(settings.filter);
    params.filter = (uint32_t)spec.filter;
    params.lobes = spec.lobes;
    params.bicubicB = (float)spec.B;
    params.bicubicC = (float)spec.C;
    params.flags = ((settings.clamp && Resampler::filterHonoursClamp(settings.filter.filter)) ? kLensCorrectGpuClamp : 0u) | ((settings.edgeMode == EdgeMode::Black) ? kLensCorrectGpuEdgeBlack : 0u) | ((settings.filter.filter != Resampler::eFilterImpulse && profile.movesPixels()) ? kLensCorrectGpuJacobian : 0u) | (settings.reverse ? kLensCorrectGpuReverse : 0u) | ((model.vignetteStrength > 0.f || model.showVignetteMask) ? kLensCorrectGpuManualVignette : 0u) | (model.showVignetteMask ? kLensCorrectGpuVignetteMask : 0u);
    if (!model.format.isNull()) {
        params.flags |= kLensCorrectGpuSample;
    }
    params.nCoordSteps = (uint32_t)profile.nCoordSteps;
    params.tca = (uint32_t)profile.tca;
    params.scaleX = (float)query.mappedScale.toOfxPointD().x;
    params.scaleY = (float)query.mappedScale.toOfxPointD().y;
    params.formatX1 = (float)model.format.x1;
    params.formatY2 = (float)model.format.y2;
    params.normScale = (float)profile.normScale;
    params.normUnScale = (float)profile.normUnScale;
    params.centerX = (float)profile.centerX;
    params.centerY = (float)profile.centerY;
    params.vignetting = (uint32_t)profile.vignetting;
    params.vignetteStrength = model.vignetteStrength;
    params.vignetteRadius = model.vignetteRadius;
    params.vignetteSteepness = model.vignetteSteepness;
    params.w2 = 0.5f * (float)model.format.width();
    params.h2 = 0.5f * (float)model.format.height();
    params.invMaxR = (params.w2 > 0.f && params.h2 > 0.f) ? 1.f / std::hypot(params.w2, params.h2) : 0.f;
    std::memcpy(params.tcaTerms, profile.tcaTerms, sizeof(params.tcaTerms));
    std::memcpy(params.vignettingTerms, profile.vignettingTerms, sizeof(profile.vignettingTerms));
    for (int i = 0; i < profile.nCoordSteps; ++i) {
        params.coord[6 * i] = (uint32_t)profile.coord[i].op;
        for (int t = 0; t < 5; ++t) {
            params.coord[6 * i + 1 + t] = floatBits(profile.coord[i].terms[t]);
        }
    }

    // The Source cropped to its region of definition, as the CPU fetches it, is both sampled and
    // blended under the mask and mix.
    const StagePlan plan = resolveGpuPlan(query);
    GpuRenderArgs cropped = args;
    const int sourceInput = plan.sourceInput;
    const bool sourceStaged = (sourceInput >= 0) && (sourceInput < (int)cropped.inputs.size());
    if (sourceStaged && !stageGpuInputView(*this, args, sourceInput, &cropped.inputs[sourceInput])) {
        return eStatusFailed;
    }
    if (!sourceStaged || !cropped.inputs[sourceInput].buffer) {
        params.flags &= ~kLensCorrectGpuSample;
    }

    PixelKernelGpu op;
    op.kernel = (int)gpu::GpuKernelId::lenscorrect;
    op.setParams(params);

    return recordStagesGpuKernelInputs(plan, cropped, op, std::span<const GpuImageView>());
#else
    Q_UNUSED(args);

    return eStatusFailed;
#endif
} // LensCorrect::renderOpGpu

NATRON_NAMESPACE_EXIT
