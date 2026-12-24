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

#include "IccTransform.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <type_traits>

#include <lcms2.h>

NATRON_NAMESPACE_ENTER

namespace {

const std::size_t kBlockPixels = 256;
const int kMaxChannels = 4;

void
logHandler(cmsContext context, cmsUInt32Number /*code*/, const char* message)
{
    QString* log = static_cast<QString*>(cmsGetContextUserData(context));
    if (log == nullptr || message == nullptr) {
        return;
    }
    if (!log->isEmpty()) {
        *log += QLatin1String("; ");
    }
    *log += QString::fromUtf8(message).left(200);
}

struct ProfileCloser {
    void operator()(void* profile) const { cmsCloseProfile(profile); }
};
typedef std::unique_ptr<void, ProfileCloser> ProfileHandle;

struct ContextDeleter {
    void operator()(cmsContext context) const { cmsDeleteContext(context); }
};
typedef std::unique_ptr<std::remove_pointer<cmsContext>::type, ContextDeleter> ContextHandle;

ProfileHandle
openProfile(cmsContext context, const IccProfile& profile)
{
    const IccProfile::Bytes& bytes = profile.bytes();
    return ProfileHandle(cmsOpenProfileFromMemTHR(context, bytes.data(), static_cast<cmsUInt32Number>(bytes.size())));
}

// Both comparisons are false for NaN, which therefore becomes 0.
inline float
limited(float value, float top)
{
    return value > 0.f ? (value < top ? value : top) : 0.f;
}

void
limit(const float* in, float* out, std::size_t count, float top)
{
    for (std::size_t i = 0; i < count; ++i) {
        out[i] = limited(in[i], top);
    }
}

bool
isIntent(int intent)
{
    return intent >= 0 && intent < IccProfile::kIntentCount;
}

void
setError(QString* error, const QString& text)
{
    if (error != nullptr) {
        *error = text;
    }
}

// Sets *error and returns false when the profile cannot take the role.
bool
checkRole(const IccProfile::Ptr& profile, const char* role, bool cmykAllowed, QString* error)
{
    const QString roleName = QString::fromLatin1(role);
    if (!profile) {
        setError(error, QStringLiteral("no %1 profile is set").arg(roleName));
        return false;
    }
    if (profile->isRgb() || (cmykAllowed && profile->canProof())) {
        return true;
    }
    QString reason;
    if (profile->kind() == IccProfile::eKindUnsupported) {
        reason = profile->unsupportedReason();
    } else if (profile->colorSpace() == IccProfile::eSpaceCmyk) {
        reason = QStringLiteral("CMYK profiles can only be proofed");
    } else {
        reason = QStringLiteral("not an RGB profile");
    }
    setError(error, QStringLiteral("%1: cannot be used as the %2 profile (%3)").arg(profile->name(), roleName, reason));
    return false;
}

IccProfile::Ptr
makeWideContainer()
{
    const ContextHandle context(cmsCreateContext(nullptr, nullptr));
    if (!context) {
        return IccProfile::Ptr();
    }
    const cmsCIExyY white = { 0.3127, 0.3290, 1. };
    const cmsCIExyYTRIPLE primaries = { { 0.708, 0.292, 1. }, { 0.170, 0.797, 1. }, { 0.131, 0.046, 1. } };
    cmsToneCurve* curve = cmsBuildGamma(context.get(), 2.4);
    if (curve == nullptr) {
        return IccProfile::Ptr();
    }
    cmsToneCurve* const curves[3] = { curve, curve, curve };
    const ProfileHandle handle(cmsCreateRGBProfileTHR(context.get(), &white, &primaries, curves));
    cmsFreeToneCurve(curve);
    cmsUInt32Number size = 0;
    if (!handle || !cmsSaveProfileToMem(handle.get(), nullptr, &size)) {
        return IccProfile::Ptr();
    }
    IccProfile::Bytes bytes(size);
    if (!cmsSaveProfileToMem(handle.get(), bytes.data(), &size)) {
        return IccProfile::Ptr();
    }
    // lcms2 stamps the current time into the header, which would change the hash on every run.
    const unsigned char date[12] = { 0x07, 0xE4, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0 };
    std::memcpy(bytes.data() + 24, date, sizeof(date));
    QString ignored;
    return IccProfile::fromBytes(bytes, QStringLiteral("Rec.2020 gamma 2.4"), &ignored);
}

} // namespace

// One lcms2 transform between two profiles, in a context of its own.
class IccTransform::Link {
public:
    // A null target stands for Lab. The source is read with sourceIntent, and the white and black
    // points are matched for the target with intent.
    static LinkPtr create(const IccProfile& source, Intent sourceIntent, const IccProfile* target, Intent intent, bool blackPointCompensation, QString* error)
    {
        std::shared_ptr<Link> link(new Link);
        const bool sourceIsCmyk = source.colorSpace() == IccProfile::eSpaceCmyk;
        const bool targetIsCmyk = target != nullptr && target->colorSpace() == IccProfile::eSpaceCmyk;
        link->_outputChannels = targetIsCmyk ? 4 : 3;
        // lcms2 counts float ink in percent.
        link->_deviceTop = targetIsCmyk ? 100.f : 1.f;

        QString log;
        link->_context = cmsCreateContext(nullptr, &log);
        if (link->_context != nullptr) {
            cmsSetLogErrorHandlerTHR(link->_context, &logHandler);
            const ProfileHandle from = openProfile(link->_context, source);
            const ProfileHandle to = target != nullptr ? openProfile(link->_context, *target) : ProfileHandle(cmsCreateLab4ProfileTHR(link->_context, nullptr));
            if (from && to) {
                cmsHPROFILE profiles[2] = { from.get(), to.get() };
                cmsBool compensate[2] = { FALSE, blackPointCompensation ? TRUE : FALSE };
                cmsUInt32Number intents[2] = { static_cast<cmsUInt32Number>(sourceIntent), static_cast<cmsUInt32Number>(intent) };
                // Fully adapted: absolute colorimetric then differs from relative only by the
                // paper's white, not by the white of the monitor or container.
                cmsFloat64Number adaptation[2] = { 1., 1. };
                // Without NOOPTIMIZE lcms2 may merge curves into 16-bit tables.
                link->_transform = cmsCreateExtendedTransform(link->_context, 2, profiles, compensate, intents, adaptation, nullptr, 0,
                                                              sourceIsCmyk ? TYPE_CMYK_FLT : TYPE_RGB_FLT, targetIsCmyk ? TYPE_CMYK_FLT : (target != nullptr ? TYPE_RGB_FLT : TYPE_Lab_FLT),
                                                              cmsFLAGS_NOCACHE | cmsFLAGS_NOOPTIMIZE);
            }
            // The context outlives the local log.
            cmsSetLogErrorHandlerTHR(link->_context, nullptr);
        }
        if (link->_transform == nullptr) {
            const QString targetName = target != nullptr ? target->name() : QStringLiteral("Lab");
            QString text = QStringLiteral("cannot convert from %1 to %2").arg(source.name(), targetName);
            if (!log.isEmpty()) {
                text += QLatin1String(" (") + log + QLatin1Char(')');
            }
            setError(error, text);
            return LinkPtr();
        }
        return link;
    }

    ~Link()
    {
        if (_transform != nullptr) {
            cmsDeleteTransform(_transform);
        }
        if (_context != nullptr) {
            cmsDeleteContext(_context);
        }
    }

    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;

    void run(const float* in, float* out, std::size_t pixels) const { cmsDoTransform(_transform, in, out, static_cast<cmsUInt32Number>(pixels)); }

    int outputChannels() const { return _outputChannels; }
    float deviceTop() const { return _deviceTop; }

private:
    Link()
        : _context(nullptr)
        , _transform(nullptr)
        , _outputChannels(3)
        , _deviceTop(1.f)
    {
    }

    cmsContext _context;
    cmsHTRANSFORM _transform;
    int _outputChannels;
    float _deviceTop;
};

IccTransform::IccTransform()
    : _isFile(false)
    , _isDistance(false)
{
}

bool
IccTransform::usesBlackPointCompensation(Intent intent, const IccProfile& target)
{
    switch (intent) {
    case eIntentRelativeColorimetric:
        return true;
    case eIntentSaturation:
        // lcms2 always compensates here for version 4 profiles.
        return target.version() < 4.;
    case eIntentPerceptual:
    case eIntentAbsoluteColorimetric:
        break;
    }
    return false;
}

IccProfile::Ptr
IccTransform::wideContainer()
{
    static const IccProfile::Ptr container = makeWideContainer();
    return container;
}

IccTransform::Ptr
IccTransform::convert(const IccProfile::Ptr& source, const Step& target, const char* role, bool isFile, QString* error)
{
    if (!checkRole(source, "picture", false, error) || !checkRole(target.profile, role, false, error)) {
        return Ptr();
    }
    if (!isIntent(target.intent)) {
        setError(error, QStringLiteral("%1: unknown rendering intent").arg(target.profile->name()));
        return Ptr();
    }
    const bool compensate = target.blackPointCompensation && usesBlackPointCompensation(target.intent, *target.profile);
    const LinkPtr link = Link::create(*source, target.intent, target.profile.get(), target.intent, compensate, error);
    if (!link) {
        return Ptr();
    }
    std::shared_ptr<IccTransform> result(new IccTransform);
    result->_links.push_back(link);
    result->_outputProfile = target.profile;
    result->_isFile = isFile;
    return result;
}

IccTransform::Ptr
IccTransform::toFile(const IccProfile::Ptr& picture, const Step& file, QString* error)
{
    return convert(picture, file, "file", true, error);
}

IccTransform::Ptr
IccTransform::toMonitor(const IccProfile::Ptr& source, const Step& monitor, QString* error)
{
    return convert(source, monitor, "monitor", false, error);
}

IccTransform::Ptr
IccTransform::proof(const Ptr& file, const Step& paper, Simulation simulation, QString* error)
{
    if (!file || !file->_isFile) {
        setError(error, QStringLiteral("a proof needs a conversion to a file profile"));
        return Ptr();
    }
    if (!checkRole(paper.profile, "proof", true, error)) {
        return Ptr();
    }
    if (!isIntent(paper.intent)) {
        setError(error, QStringLiteral("%1: unknown rendering intent").arg(paper.profile->name()));
        return Ptr();
    }
    const IccProfile::Ptr container = wideContainer();
    if (!container) {
        setError(error, QStringLiteral("cannot create the proof's colour space"));
        return Ptr();
    }

    const bool compensate = paper.blackPointCompensation && usesBlackPointCompensation(paper.intent, *paper.profile);
    const LinkPtr print = Link::create(*file->_outputProfile, paper.intent, paper.profile.get(), paper.intent, compensate, error);
    if (!print) {
        return Ptr();
    }
    const Intent viewIntent = simulation == eSimulatePaperAndInk ? eIntentAbsoluteColorimetric : eIntentRelativeColorimetric;
    const LinkPtr view = Link::create(*paper.profile, eIntentRelativeColorimetric, container.get(), viewIntent, simulation == eSimulateNothing, error);
    if (!view) {
        return Ptr();
    }

    std::shared_ptr<IccTransform> result(new IccTransform);
    result->_links = file->_links;
    result->_links.push_back(print);
    result->_links.push_back(view);
    result->_outputProfile = container;
    return result;
}

IccTransform::Ptr
IccTransform::distance(const IccProfile::Ptr& picture, const IccProfile::Ptr& target, QString* error, bool blackPointCompensation)
{
    if (!checkRole(picture, "picture", false, error) || !checkRole(target, "target", true, error)) {
        return Ptr();
    }
    const Intent relative = eIntentRelativeColorimetric;
    const LinkPtr reference = Link::create(*picture, relative, nullptr, relative, false, error);
    const LinkPtr there = reference ? Link::create(*picture, relative, target.get(), relative, blackPointCompensation, error) : LinkPtr();
    const LinkPtr back = there ? Link::create(*target, relative, nullptr, relative, blackPointCompensation, error) : LinkPtr();
    if (!back) {
        return Ptr();
    }
    std::shared_ptr<IccTransform> result(new IccTransform);
    result->_links.push_back(there);
    result->_links.push_back(back);
    result->_reference = reference;
    result->_isDistance = true;
    return result;
}

void
IccTransform::apply(const float* in, float* out, std::size_t pixels) const
{
    float picture[kBlockPixels * 3];
    float buffers[2][kBlockPixels * kMaxChannels];

    while (pixels > 0) {
        const std::size_t n = std::min(pixels, kBlockPixels);
        limit(in, picture, n * 3, 1.f);

        const float* from = picture;
        for (std::size_t i = 0; i < _links.size(); ++i) {
            const Link& link = *_links[i];
            float* const to = buffers[i & 1];
            link.run(from, to, n);
            const bool toLab = _isDistance && i + 1 == _links.size();
            if (!toLab) {
                // lcms2's float formats let matrix profiles leave the device range, which no file
                // or printer can.
                limit(to, to, n * link.outputChannels(), link.deviceTop());
            }
            from = to;
        }

        if (_isDistance) {
            float own[kBlockPixels * 3];
            _reference->run(picture, own, n);
            for (std::size_t i = 0; i < n; ++i) {
                const float dL = from[3 * i] - own[3 * i];
                const float da = from[3 * i + 1] - own[3 * i + 1];
                const float db = from[3 * i + 2] - own[3 * i + 2];
                out[i] = std::sqrt(dL * dL + da * da + db * db);
            }
            out += n;
        } else {
            std::memcpy(out, from, n * 3 * sizeof(float));
            out += n * 3;
        }
        in += n * 3;
        pixels -= n;
    }
}

NATRON_NAMESPACE_EXIT
