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

#ifndef Engine_Output_OutputRecipe_h
#define Engine_Output_OutputRecipe_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

#include <QByteArray>
#include <QJsonObject>
#include <QString>

#include "Engine/Icc/IccProfile.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A named description of the file a print or web output gets and of the paper it is proofed
 * on. The file profile is what the written pixels are converted to; the proof profile only drives
 * the preview, since labs offer their paper profiles for proofing and expect ordinary RGB files.
 *
 * A plain value: copying it copies everything, including the JSON fields this version does not
 * know, which toJson() writes back.
 **/
class OutputRecipe {
public:
    enum SizeMode {
        eSizePrint, ///< fit inside printWidth x printHeight at ppi, in either orientation
        eSizeLongEdge, ///< the long edge becomes longEdge pixels
        eSizeFull, ///< the picture's own pixels, no resize
    };

    enum PrintUnit {
        eUnitInch,
        eUnitCentimetre,
    };

    enum FileType {
        eFileJpeg,
        eFileTiff,
        eFilePng,
    };

    // ICC rendering intents, numbered as in ICC.
    enum Intent {
        eIntentPerceptual = 0,
        eIntentRelative = 1,
        eIntentSaturation = 2,
        eIntentAbsolute = 3,
    };

    enum {
        kFormatVersion = 1
    };

    struct ProfileRef {
        enum Kind {
            eKindNone,
            eKindBuiltin, ///< one of the profiles compiled into the application
            eKindFile, ///< an ICC file, found by sha256 first and by name second
            eKindPicture, ///< no conversion: the picture's own colour space
            eKindProof, ///< the proof profile; needs allowProofProfileAsFileProfile
        };

        Kind kind = eKindNone;
        IccProfile::Builtin builtin = IccProfile::eBuiltinSRGB;
        // The file name the profile was imported under.
        QString name;
        // Lower-case hex SHA-256 of the profile bytes.
        QString sha256;

        static ProfileRef none();
        static ProfileRef fromBuiltin(IccProfile::Builtin which);
        static ProfileRef fromFile(const QString& name, const QString& sha256);
        static ProfileRef fromProfile(const IccProfile& profile, const QString& fileName);
        static ProfileRef picture();
        static ProfileRef sameAsProof();

        bool operator==(const ProfileRef& other) const;
        bool operator!=(const ProfileRef& other) const { return !(*this == other); }

        QString displayName() const;
    };

    struct Problem {
        QString field;
        QString message;
    };

    struct Check {
        enum Level {
            eLevelNote,
            eLevelWarning,
            eLevelError,
        };

        enum Code {
            eCodeNoName,
            eCodeNoId,
            eCodeBadPrintSize,
            eCodeBadPpi,
            eCodeBadLongEdge,
            eCodeBadQuality,
            eCodeBadBitDepth,
            eCodeNoFileProfile,
            eCodeProofAsFileNotAllowed,
            eCodeFileProfileNeedsProof,
            eCodeBadProfileRef,
            eCodeNoProofProfile,
            eCodeBadProofProfileKind,
            eCodeViewWithoutDisplay,
        };

        Level level;
        Code code;
        QString field;
        QString message;
    };

    struct ResolvedSize {
        bool valid = false;
        int width = 0;
        int height = 0;
        // The pixels per inch the file is written for; zero, with sourcePpi, when the recipe's ppi
        // is not positive, which only the print size mode refuses.
        double ppi = 0.;
        // The picture's own pixels per printed inch: below ppi means the picture is enlarged.
        double sourcePpi = 0.;
        bool upscaled = false;
        // The print and the picture, oriented like the picture, in the recipe's unit. Zero outside
        // the print size mode.
        double printWidth = 0.;
        double printHeight = 0.;
        double imageWidth = 0.;
        double imageHeight = 0.;
        // The part of the print the picture leaves empty, in the recipe's unit.
        double borderWidth = 0.;
        double borderHeight = 0.;
    };

    OutputRecipe();

    QString id;
    int revision;
    QString name;
    QString notes;

    SizeMode sizeMode;
    double printWidth;
    double printHeight;
    PrintUnit printUnit;
    double ppi;
    int longEdge;

    ProfileRef fileProfile;
    ProfileRef proofProfile;

    FileType fileType;
    int quality;
    int bitDepth;

    Intent proofIntent;
    bool proofBlackPointCompensation;
    Intent fileIntent;
    bool fileBlackPointCompensation;
    bool simulatePaperWhite;
    bool simulateInkBlack;
    bool embedProfile;
    bool allowProofProfileAsFileProfile;

    // Empty means the project's own display and view.
    QString pictureDisplay;
    QString pictureView;

    /**
     * @brief Parses one recipe. Returns false when the text is not a recipe this version can read:
     * not JSON, another format, a newer format version or no ID. Every field that cannot be read is
     * reported in @p problems and keeps its default; @p problems may be null.
     **/
    static bool fromJson(const QByteArray& json, OutputRecipe* recipe, std::vector<Problem>* problems);
    static bool fromJsonObject(const QJsonObject& object, OutputRecipe* recipe, std::vector<Problem>* problems);

    QByteArray toJson() const;
    QJsonObject toJsonObject() const;

    /**
     * @brief SHA-256 over every field that changes the written file or the proof: not the ID, the
     * revision, the name or the notes, nor the size fields of the other size modes or the quality
     * of a file type other than JPEG.
     **/
    QByteArray contentHash() const;
    QString contentHashHex() const { return QString::fromLatin1(contentHash().toHex()); }

    /**
     * @brief The output pixels for a picture of the given size. The print shape is matched to the
     * picture's orientation and the picture fits inside it with its proportions kept.
     **/
    ResolvedSize resolveSize(int pictureWidth, int pictureHeight) const;

    /**
     * @brief The checks that need no picture and no profile file.
     **/
    std::vector<Check> validate() const;
    static bool hasErrors(const std::vector<Check>& checks);

    // Black point compensation does nothing for perceptual tables, and showing the paper white
    // without the ink black would show a print with a black no paper reaches.
    bool effectiveFileBlackPointCompensation() const { return fileBlackPointCompensation && fileIntent != eIntentPerceptual; }
    bool effectiveProofBlackPointCompensation() const { return proofBlackPointCompensation && proofIntent != eIntentPerceptual; }
    bool effectiveSimulateInkBlack() const { return simulateInkBlack || simulatePaperWhite; }

    // The file profile, with "same as proof" replaced by the proof profile.
    ProfileRef effectiveFileProfile() const;

    bool isShipped() const { return isShippedId(id); }

    /**
     * @brief A new recipe with the same settings, a new ID, revision 0 and @p newName.
     **/
    OutputRecipe duplicate(const QString& newName) const;

    static QString newId();
    static bool isShippedId(const QString& id);
    static std::vector<OutputRecipe> shippedRecipes();
    static OutputRecipe shippedRecipe(const QString& id, bool* found);

    static const char* fileTypeId(FileType type);
    static const char* fileTypeExtension(FileType type);
    static QString fileTypeLabel(FileType type);
    static const char* intentId(Intent intent);
    static QString intentLabel(Intent intent);
    static const char* builtinId(IccProfile::Builtin which);
    static QString builtinLabel(IccProfile::Builtin which);
    static bool builtinFromId(const QString& id, IccProfile::Builtin* which);
    static double unitsPerInch(PrintUnit unit);
    static const char* unitId(PrintUnit unit);

    // The object the recipe was read from; toJson() writes back the fields it does not know.
    const QJsonObject& sourceObject() const { return _source; }

private:
    QJsonObject _source;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Output_OutputRecipe_h
