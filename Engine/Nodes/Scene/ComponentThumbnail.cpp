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

#include "ComponentThumbnail.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <limits>
#include <memory>
#include <vector>

#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include <OpenColorIO/OpenColorIO.h>
#include <OpenImageIO/imageio.h>

#include "Engine/Nodes/IO/IoColorSpace.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"

NATRON_NAMESPACE_ENTER

namespace ComponentThumbnail {
const char* const kFileName = "thumbnail.png";
} // namespace ComponentThumbnail

namespace {
unsigned char
quantize(float value)
{
    // NaN fails both comparisons and lands on 0.
    if (!(value > 0.f)) {
        return 0;
    }
    if (value >= 1.f) {
        return 255;
    }

    return (unsigned char)std::floor(value * 255.f + 0.5f);
}

std::string
toStdString(const QString& s)
{
    return s.toStdString();
}

bool
samePath(const QString& a,
         const QString& b)
{
    const QString canonicalA = QFileInfo(a).canonicalFilePath();

    return !canonicalA.isEmpty() && (canonicalA == QFileInfo(b).canonicalFilePath());
}

bool
copyBytes(const QString& source,
          const QString& path,
          std::string* error)
{
    QFile in(source);
    if (!in.open(QIODevice::ReadOnly)) {
        *error = toStdString(QString::fromUtf8("Cannot read %1: %2").arg(source, in.errorString()));

        return false;
    }
    const QByteArray bytes = in.readAll();
    in.close();
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || (out.write(bytes) != bytes.size()) || !out.commit()) {
        *error = toStdString(QString::fromUtf8("Cannot write %1: %2").arg(path, out.errorString()));

        return false;
    }

    return true;
}
} // anonymous namespace

bool
ComponentThumbnail::writePng(const float* rgba,
                             int width,
                             int height,
                             bool premultiplied,
                             const Project& project,
                             const QString& path,
                             std::string* error)
{
    return writePngFromSpace(rgba, width, height, premultiplied, project.getWorkingColorSpace(), project, path, error);
}

bool
ComponentThumbnail::writePngFromSpace(const float* rgba,
                                      int width,
                                      int height,
                                      bool premultiplied,
                                      const std::string& fromSpace,
                                      const Project& project,
                                      const QString& path,
                                      std::string* error)
{
    if (!rgba || (width <= 0) || (height <= 0)) {
        *error = "the thumbnail image is empty";

        return false;
    }
    const std::string file = path.toStdString();
    const std::string outputSpace = IoColorSpace::defaultOutputSpace(project, file, eFileColorCategory8Bit);
    OCIO_NAMESPACE::ConstCPUProcessorRcPtr toOutput;
    if (!IoColorSpace::processor(project, fromSpace, outputSpace, std::vector<std::pair<std::string, std::string>>(), &toOutput, error)) {
        return false;
    }

    const std::size_t rowFloats = std::size_t(width) * 4;
    std::vector<unsigned char> pixels(rowFloats * std::size_t(height));
    std::vector<float> row(rowFloats);
    for (int y = 0; y < height; ++y) {
        std::copy(rgba + rowFloats * std::size_t(y), rgba + rowFloats * std::size_t(y + 1), row.begin());
        if (premultiplied) {
            for (int x = 0; x < width; ++x) {
                float* pixel = &row[std::size_t(x) * 4];
                // The reciprocal of a subnormal alpha is infinite, and would turn a zero colour to NaN.
                if (pixel[3] >= std::numeric_limits<float>::min()) {
                    const float unpremult = 1.f / pixel[3];
                    pixel[0] *= unpremult;
                    pixel[1] *= unpremult;
                    pixel[2] *= unpremult;
                }
            }
        }
        if (toOutput && !IoColorSpace::convertRow(*toOutput, row.data(), width, 4, error)) {
            return false;
        }
        unsigned char* out = &pixels[rowFloats * std::size_t(y)];
        for (std::size_t i = 0; i < rowFloats; ++i) {
            out[i] = quantize(row[i]);
        }
    }

    // OIIO picks the format from the extension, so the file written first keeps .png.
    const QString partial = path + QString::fromUtf8(".partial.png");
    const std::string partialFile = partial.toStdString();
    std::unique_ptr<OIIO::ImageOutput> output = OIIO::ImageOutput::create(partialFile);
    if (!output) {
        *error = OIIO::geterror();

        return false;
    }
    OIIO::ImageSpec spec(width, height, 4, OIIO::TypeDesc::UINT8);
    spec.alpha_channel = 3;
    // Without this OIIO divides RGB by alpha once more on the way out.
    spec.attribute("oiio:UnassociatedAlpha", 1);
    if (!outputSpace.empty()) {
        spec.attribute("oiio:ColorSpace", IoColorSpace::fileTag(project, outputSpace));
    }
    bool ok = output->open(partialFile, spec) && output->write_image(OIIO::TypeDesc::UINT8, pixels.data());
    ok = output->close() && ok;
    if (!ok) {
        *error = output->geterror();
        QFile::remove(partial);

        return false;
    }
    if (std::rename(partialFile.c_str(), file.c_str()) != 0) {
        *error = toStdString(QString::fromUtf8("Cannot write %1.").arg(path));
        QFile::remove(partial);

        return false;
    }

    return true;
} // ComponentThumbnail::writePngFromSpace

bool
ComponentThumbnail::writeFromFile(const Project& project,
                                  const QString& source,
                                  const QString& path,
                                  std::string* error)
{
    if (!QFileInfo(source).isFile()) {
        *error = toStdString(QString::fromUtf8("%1 is not a file").arg(source));

        return false;
    }
    if (samePath(source, path)) {
        return true;
    }
    if (QFileInfo(source).suffix().toLower() == QString::fromUtf8("png")) {
        return copyBytes(source, path, error);
    }

    const std::string sourceFile = source.toStdString();
    std::unique_ptr<OIIO::ImageInput> input = OIIO::ImageInput::open(sourceFile);
    if (!input) {
        *error = OIIO::geterror();

        return false;
    }
    const OIIO::ImageSpec spec = input->spec();
    const int width = spec.width;
    const int height = spec.height;
    const int channels = spec.nchannels;
    if ((width <= 0) || (height <= 0) || (channels <= 0)) {
        *error = toStdString(QString::fromUtf8("%1 holds no pixels").arg(source));

        return false;
    }
    std::vector<float> pixels(std::size_t(width) * std::size_t(height) * std::size_t(channels));
    const bool read = input->read_image(0, 0, 0, channels, OIIO::TypeDesc::FLOAT, pixels.data());
    if (!read) {
        *error = input->geterror();

        return false;
    }
    input->close();

    const int alpha = ((spec.alpha_channel >= 0) && (spec.alpha_channel < channels)) ? spec.alpha_channel : -1;
    const bool hasColour = channels >= 3;
    std::vector<float> rgba(std::size_t(width) * std::size_t(height) * 4);
    for (std::size_t i = 0, n = std::size_t(width) * std::size_t(height); i < n; ++i) {
        const float* in = &pixels[i * std::size_t(channels)];
        float* out = &rgba[i * 4];
        out[0] = in[0];
        out[1] = hasColour ? in[1] : in[0];
        out[2] = hasColour ? in[2] : in[0];
        out[3] = (alpha >= 0) ? in[alpha] : 1.f;
    }

    // OpenImageIO hands out associated alpha whatever the file stores.
    return writePngFromSpace(rgba.data(), width, height, alpha >= 0, IoColorSpace::defaultInputSpace(project, sourceFile, spec), project, path, error);
} // ComponentThumbnail::writeFromFile

NATRON_NAMESPACE_EXIT
