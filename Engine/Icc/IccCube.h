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

#ifndef Engine_Icc_IccCube_h
#define Engine_Icc_IccCube_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <memory>
#include <vector>

#include <QByteArray>
#include <QString>

#include <OpenColorIO/OpenColorIO.h>

#include "Engine/Icc/IccProfile.h"
#include "Engine/Icc/IccTransform.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A 3D table sampled from an IccTransform, for a path that can only run OpenColorIO
 * transforms (the viewer's display processor and its GPU shader).
 *
 * A cube never changes after bake() returns it, so a shared pointer to it can go to any thread. Its
 * key() names what it was sampled from; two cubes of equal size and value range but different
 * content have different keys, which OpenColorIO's own cache identifier does not guarantee for an
 * in-memory table.
 **/
class IccCube {
public:
    typedef std::shared_ptr<const IccCube> Ptr;

    enum Content {
        eContentProof, ///< the proofed colour, in wideContainer()
        eContentMonitor, ///< the colour in the monitor's device values
        eContentDistance, ///< IccTransform::distance(), divided by distanceScale and limited to 0-1
    };

    /**
     * @brief Everything a cube is sampled from. Only the fields of the chosen content are used, and
     * only those are part of the key.
     **/
    struct Description {
        Content content = eContentProof;
        // The encoding of the cube's input: inputEncoding() of the picture's profile.
        IccProfile::Ptr input;
        // Proof: the file the picture is written to, and the paper it is proofed on.
        IccTransform::Step file;
        IccTransform::Step paper;
        IccTransform::Simulation simulation = IccTransform::eSimulateInk;
        // Monitor: the monitor the input is converted to.
        IccTransform::Step monitor;
        // Distance: the target the picture is compared to. Its black point compensation is the
        // distance's.
        IccTransform::Step target;
        // Points per side: 33 for a quick first cube, 65 for the accurate one.
        int gridSize = 33;
        // Distance: the dE76 that reads as 1.
        double distanceScale = 100.;
    };

    /**
     * @brief The encoding a cube takes for a picture: the picture's own profile when it is one of
     * the built-in profiles, else IccTransform::wideContainer(). Null only if @p picture is null
     * and the container cannot be made.
     **/
    static IccProfile::Ptr inputEncoding(const IccProfile::Ptr& picture);

    /**
     * @brief SHA-256 over the profiles' hashes, intents, black point compensation, simulation,
     * grid size, content, scale and the format version, each written with its length so no two
     * descriptions share a serialisation. Needs no transform; 32 bytes.
     **/
    static QByteArray key(const Description& description);

    /**
     * @brief Samples the cube. Returns a null pointer on failure with *error set, or when
     * @p cancel turns true, with *error left empty. @p cancel is read between slices, so a cancel
     * returns after at most one slice more per thread.
     *
     * Uses the calling thread and the global pool through parallelForOnGlobalPool(), so it may be
     * called from a pool thread without waiting on work nobody can start.
     **/
    static Ptr bake(const Description& description, const std::atomic<bool>* cancel, QString* error);

    const QByteArray& key() const { return _key; }
    QString keyHex() const { return QString::fromLatin1(_key.toHex()); }
    Content content() const { return _content; }
    int gridSize() const { return _gridSize; }

    // 3, or 1 for a distance cube.
    int channels() const { return _channels; }

    // 1 for the colour contents.
    double distanceScale() const { return _distanceScale; }

    // The encoding the cube was sampled from: Description::input.
    const IccProfile::Ptr& inputProfile() const { return _input; }

    // The encoding of the colours: wideContainer() for a proof, the monitor's profile for a monitor;
    // null for a distance cube.
    const IccProfile::Ptr& outputProfile() const { return _outputProfile; }

    // channels() floats per point, red varying fastest, then green, then blue.
    const std::vector<float>& values() const { return _values; }

    /**
     * @brief The table as an OpenColorIO transform with tetrahedral interpolation. A distance cube
     * repeats its value in all three channels.
     *
     * Make its processor from a config whose processor cache is off: OpenColorIO keys an in-memory
     * table by size and value range only, and may hand back another cube's processor.
     **/
    OCIO_NAMESPACE::Lut3DTransformRcPtr toLut3D() const;

private:
    IccCube();

    QByteArray _key;
    Content _content;
    int _gridSize;
    int _channels;
    double _distanceScale;
    IccProfile::Ptr _input;
    IccProfile::Ptr _outputProfile;
    std::vector<float> _values;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Icc_IccCube_h
