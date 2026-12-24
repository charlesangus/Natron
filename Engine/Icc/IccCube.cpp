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

#include "IccCube.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>

#include <QCryptographicHash>
#include <QThread>

#include "Engine/PoolParallelFor.h"

NATRON_NAMESPACE_ENTER

namespace {

// Bump when the sampling or the serialisation of the key changes.
const quint32 kFormatVersion = 1;

const int kMinGridSize = 2;
const int kMaxGridSize = 129;

// Fields are length-prefixed and tagged, so no two descriptions serialise to the same bytes.
class KeyBuilder {
public:
    void addBytes(const QByteArray& bytes)
    {
        addNumber(static_cast<quint64>(bytes.size()));
        _data.append(bytes);
    }

    void addNumber(quint64 value)
    {
        for (int i = 0; i < 8; ++i) {
            _data.append(static_cast<char>((value >> (8 * i)) & 0xff));
        }
    }

    void addDouble(double value)
    {
        quint64 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        addNumber(bits);
    }

    void addProfile(const IccProfile::Ptr& profile)
    {
        if (profile) {
            addNumber(1);
            addBytes(profile->sha256());
        } else {
            addNumber(0);
        }
    }

    // What the conversion does: black point compensation counts only where it changes the result.
    void addStep(const IccTransform::Step& step)
    {
        addProfile(step.profile);
        addNumber(static_cast<quint64>(step.intent));
        const bool compensates = step.profile && step.blackPointCompensation && IccTransform::usesBlackPointCompensation(step.intent, *step.profile);
        addNumber(compensates ? 1 : 0);
    }

    QByteArray digest() const { return QCryptographicHash::hash(_data, QCryptographicHash::Sha256); }

private:
    QByteArray _data;
};

void
setError(QString* error, const QString& text)
{
    if (error != nullptr) {
        *error = text;
    }
}

bool
isCancelled(const std::atomic<bool>* cancel)
{
    return cancel != nullptr && cancel->load();
}

} // namespace

IccCube::IccCube()
    : _content(eContentProof)
    , _gridSize(0)
    , _channels(3)
    , _distanceScale(1.)
{
}

IccProfile::Ptr
IccCube::inputEncoding(const IccProfile::Ptr& picture)
{
    if (picture) {
        const IccProfile::Builtin builtins[] = { IccProfile::eBuiltinSRGB, IccProfile::eBuiltinAdobeRgb, IccProfile::eBuiltinDisplayP3 };
        for (const IccProfile::Builtin which : builtins) {
            const IccProfile::Ptr known = IccProfile::builtin(which);
            if (known && known->sha256() == picture->sha256()) {
                return picture;
            }
        }
    }
    return IccTransform::wideContainer();
}

QByteArray
IccCube::key(const Description& d)
{
    KeyBuilder k;
    k.addNumber(kFormatVersion);
    k.addNumber(static_cast<quint64>(d.content));
    k.addProfile(d.input);
    k.addNumber(static_cast<quint64>(d.gridSize));
    switch (d.content) {
    case eContentProof:
        k.addStep(d.file);
        k.addStep(d.paper);
        k.addNumber(static_cast<quint64>(d.simulation));
        break;
    case eContentMonitor:
        k.addStep(d.monitor);
        break;
    case eContentDistance:
        k.addProfile(d.target.profile);
        k.addNumber(d.target.blackPointCompensation ? 1 : 0);
        k.addDouble(d.distanceScale);
        break;
    }
    return k.digest();
}

IccCube::Ptr
IccCube::bake(const Description& d, const std::atomic<bool>* cancel, QString* error)
{
    if (!d.input) {
        setError(error, QStringLiteral("a cube needs an input encoding"));
        return Ptr();
    }
    if (d.gridSize < kMinGridSize || d.gridSize > kMaxGridSize) {
        setError(error, QStringLiteral("a cube has %1 to %2 points per side, not %3").arg(kMinGridSize).arg(kMaxGridSize).arg(d.gridSize));
        return Ptr();
    }
    if (d.content == eContentDistance && !(d.distanceScale > 0.)) {
        setError(error, QStringLiteral("the distance scale must be positive"));
        return Ptr();
    }

    IccTransform::Ptr transform;
    switch (d.content) {
    case eContentProof: {
        const IccTransform::Ptr file = IccTransform::toFile(d.input, d.file, error);
        if (file) {
            transform = IccTransform::proof(file, d.paper, d.simulation, error);
        }
        break;
    }
    case eContentMonitor:
        transform = IccTransform::toMonitor(d.input, d.monitor, error);
        break;
    case eContentDistance:
        transform = IccTransform::distance(d.input, d.target.profile, error, d.target.blackPointCompensation);
        break;
    }
    if (!transform) {
        return Ptr();
    }
    if (isCancelled(cancel)) {
        return Ptr();
    }

    std::shared_ptr<IccCube> cube(new IccCube);
    cube->_key = key(d);
    cube->_content = d.content;
    cube->_gridSize = d.gridSize;
    cube->_channels = transform->outputChannels();
    cube->_distanceScale = d.content == eContentDistance ? d.distanceScale : 1.;
    cube->_input = d.input;
    cube->_outputProfile = transform->outputProfile();

    const int n = d.gridSize;
    const int channels = cube->_channels;
    const std::size_t plane = static_cast<std::size_t>(n) * n;
    cube->_values.assign(plane * n * channels, 0.f);
    float* const values = cube->_values.data();
    const double scale = cube->_distanceScale;
    const bool isDistance = d.content == eContentDistance;
    std::atomic<bool> stopped(false);

    // One slice per blue index. The point coordinates are rounded from doubles, so the last point
    // is exactly 1.
    const std::function<void(int)> slice = [&](int blue) {
        if (stopped.load() || isCancelled(cancel)) {
            stopped.store(true);
            return;
        }
        std::vector<float> in(plane * 3);
        const float b = static_cast<float>(static_cast<double>(blue) / (n - 1));
        for (int g = 0; g < n; ++g) {
            const float gv = static_cast<float>(static_cast<double>(g) / (n - 1));
            for (int r = 0; r < n; ++r) {
                float* p = &in[(static_cast<std::size_t>(g) * n + r) * 3];
                p[0] = static_cast<float>(static_cast<double>(r) / (n - 1));
                p[1] = gv;
                p[2] = b;
            }
        }
        float* out = values + static_cast<std::size_t>(blue) * plane * channels;
        transform->apply(in.data(), out, plane);
        if (isDistance) {
            for (std::size_t i = 0; i < plane; ++i) {
                out[i] = static_cast<float>(std::min(1., std::max(0., static_cast<double>(out[i]) / scale)));
            }
        }
    };
    parallelForOnGlobalPool(n, std::max(1, QThread::idealThreadCount()), slice);

    if (stopped.load() || isCancelled(cancel)) {
        return Ptr();
    }
    return cube;
}

OCIO_NAMESPACE::Lut3DTransformRcPtr
IccCube::toLut3D() const
{
    OCIO_NAMESPACE::Lut3DTransformRcPtr lut = OCIO_NAMESPACE::Lut3DTransform::Create(static_cast<unsigned long>(_gridSize));
    lut->setInterpolation(OCIO_NAMESPACE::INTERP_TETRAHEDRAL);
    const std::size_t n = static_cast<std::size_t>(_gridSize);
    for (std::size_t b = 0; b < n; ++b) {
        for (std::size_t g = 0; g < n; ++g) {
            for (std::size_t r = 0; r < n; ++r) {
                const float* v = &_values[((b * n + g) * n + r) * _channels];
                if (_channels == 1) {
                    lut->setValue(r, g, b, v[0], v[0], v[0]);
                } else {
                    lut->setValue(r, g, b, v[0], v[1], v[2]);
                }
            }
        }
    }
    return lut;
}

NATRON_NAMESPACE_EXIT
