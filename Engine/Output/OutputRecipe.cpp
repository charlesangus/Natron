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

#include "OutputRecipe.h"

#include <algorithm>
#include <cmath>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QSet>
#include <QUuid>

NATRON_NAMESPACE_ENTER

namespace {

const char* const kFormat = "natron.outputRecipe";

const char* const kIdWeb = "49e2b642-6dce-462f-a909-923290ecb26c";
const char* const kIdLabSrgb = "7586d2ab-eef5-45d6-8da5-5132f2618249";
const char* const kIdLabAdobe = "15d042f2-8e8c-44d0-a663-12feb0e0e154";
const char* const kIdFineArt = "b8b1bb73-0cce-4f3b-a317-9bd10d665c3c";
const char* const kIdMaster = "959403e4-a9b9-4085-876f-a7e9f2d2762a";

const double kMaxPpi = 10000.;
const int kMaxLongEdge = 1 << 17;
// A side of a few metres is already a wall; past this the value is a typing mistake.
const double kMaxPrintInches = 1000.;

QString
tr(const char* text)
{
    return QCoreApplication::translate("OutputRecipe", text);
}

QString
str(const char* text)
{
    return QString::fromLatin1(text);
}

// Every key toJsonObject() writes, at any depth. A key outside this set is kept from the source
// object; a key inside it comes from the model or is dropped, so a stale "sha256" cannot survive a
// switch to a built-in profile.
const QSet<QString>&
knownKeys()
{
    static const QSet<QString> keys = {
        str("format"),
        str("version"),
        str("id"),
        str("revision"),
        str("name"),
        str("notes"),
        str("size"),
        str("mode"),
        str("width"),
        str("height"),
        str("unit"),
        str("ppi"),
        str("longEdge"),
        str("file"),
        str("proof"),
        str("profile"),
        str("kind"),
        str("builtin"),
        str("sha256"),
        str("type"),
        str("quality"),
        str("bitDepth"),
        str("intent"),
        str("blackPointCompensation"),
        str("embedProfile"),
        str("simulatePaperWhite"),
        str("simulateInkBlack"),
        str("allowProofProfileAsFileProfile"),
        str("picture"),
        str("display"),
        str("view"),
    };

    return keys;
}

QJsonObject
mergeUnknown(const QJsonObject& source, const QJsonObject& known)
{
    QJsonObject out = known;
    for (auto it = source.constBegin(); it != source.constEnd(); ++it) {
        if (!knownKeys().contains(it.key())) {
            out.insert(it.key(), it.value());
        } else if (it.value().isObject() && out.value(it.key()).isObject()) {
            out.insert(it.key(), mergeUnknown(it.value().toObject(), out.value(it.key()).toObject()));
        }
    }

    return out;
}

class Reader {
public:
    explicit Reader(std::vector<OutputRecipe::Problem>* problems)
        : _problems(problems)
    {
    }

    void problem(const QString& field, const QString& message)
    {
        if (_problems) {
            _problems->push_back(OutputRecipe::Problem { field, message });
        }
        _count++;
    }

    int count() const { return _count; }

    QJsonObject object(const QJsonObject& parent, const char* key, const QString& path)
    {
        const QJsonValue v = parent.value(str(key));
        if (v.isUndefined()) {
            return QJsonObject();
        }
        if (!v.isObject()) {
            problem(path, tr("is not an object"));

            return QJsonObject();
        }

        return v.toObject();
    }

    void string(const QJsonObject& o, const char* key, const QString& path, QString* out)
    {
        const QJsonValue v = o.value(str(key));
        if (v.isUndefined()) {
            return;
        }
        if (!v.isString()) {
            problem(path, tr("is not text"));

            return;
        }
        *out = v.toString();
    }

    void boolean(const QJsonObject& o, const char* key, const QString& path, bool* out)
    {
        const QJsonValue v = o.value(str(key));
        if (v.isUndefined()) {
            return;
        }
        if (!v.isBool()) {
            problem(path, tr("is not true or false"));

            return;
        }
        *out = v.toBool();
    }

    void number(const QJsonObject& o, const char* key, const QString& path, double* out)
    {
        const QJsonValue v = o.value(str(key));
        if (v.isUndefined()) {
            return;
        }
        if (!v.isDouble() || !std::isfinite(v.toDouble())) {
            problem(path, tr("is not a number"));

            return;
        }
        *out = v.toDouble();
    }

    void integer(const QJsonObject& o, const char* key, const QString& path, int* out)
    {
        const QJsonValue v = o.value(str(key));
        if (v.isUndefined()) {
            return;
        }
        const double d = v.toDouble();
        if (!v.isDouble() || (d != std::floor(d)) || (std::fabs(d) > 2147483647.)) {
            problem(path, tr("is not a whole number"));

            return;
        }
        *out = static_cast<int>(d);
    }

    template <typename E>
    void choice(const QJsonObject& o, const char* key, const QString& path, const char* (*idOf)(E), int count, E* out)
    {
        QString text;
        const int before = _count;
        string(o, key, path, &text);
        if ((_count != before) || !o.contains(str(key))) {
            return;
        }
        for (int i = 0; i < count; ++i) {
            if (text == str(idOf(static_cast<E>(i)))) {
                *out = static_cast<E>(i);

                return;
            }
        }
        problem(path, tr("has the unknown value \"%1\"").arg(text));
    }

private:
    std::vector<OutputRecipe::Problem>* _problems;
    int _count = 0;
};

const char*
sizeModeId(OutputRecipe::SizeMode mode)
{
    switch (mode) {
    case OutputRecipe::eSizePrint:
        return "print";
    case OutputRecipe::eSizeLongEdge:
        return "longEdge";
    case OutputRecipe::eSizeFull:
        return "full";
    }

    return "print";
}

const char*
unitIdOf(OutputRecipe::PrintUnit unit)
{
    return OutputRecipe::unitId(unit);
}

const char*
fileTypeIdOf(OutputRecipe::FileType type)
{
    return OutputRecipe::fileTypeId(type);
}

const char*
intentIdOf(OutputRecipe::Intent intent)
{
    return OutputRecipe::intentId(intent);
}

const char*
profileKindId(OutputRecipe::ProfileRef::Kind kind)
{
    switch (kind) {
    case OutputRecipe::ProfileRef::eKindNone:
        return "none";
    case OutputRecipe::ProfileRef::eKindBuiltin:
        return "builtin";
    case OutputRecipe::ProfileRef::eKindFile:
        return "file";
    case OutputRecipe::ProfileRef::eKindPicture:
        return "picture";
    case OutputRecipe::ProfileRef::eKindProof:
        return "proof";
    }

    return "none";
}

QJsonObject
profileToJson(const OutputRecipe::ProfileRef& ref)
{
    QJsonObject o;
    o.insert(str("kind"), str(profileKindId(ref.kind)));
    if (ref.kind == OutputRecipe::ProfileRef::eKindBuiltin) {
        o.insert(str("builtin"), str(OutputRecipe::builtinId(ref.builtin)));
    } else if (ref.kind == OutputRecipe::ProfileRef::eKindFile) {
        o.insert(str("name"), ref.name);
        o.insert(str("sha256"), ref.sha256);
    }

    return o;
}

void
profileFromJson(Reader& reader, const QJsonObject& parent, const QString& path, OutputRecipe::ProfileRef* ref)
{
    if (!parent.contains(str("profile"))) {
        return;
    }
    const QJsonObject o = reader.object(parent, "profile", path);
    if (o.isEmpty()) {
        return;
    }
    OutputRecipe::ProfileRef out;
    const int before = reader.count();
    reader.choice(o, "kind", path + str(".kind"), profileKindId, 5, &out.kind);
    if (reader.count() != before) {
        return;
    }
    if (out.kind == OutputRecipe::ProfileRef::eKindBuiltin) {
        QString id;
        reader.string(o, "builtin", path + str(".builtin"), &id);
        if (!OutputRecipe::builtinFromId(id, &out.builtin)) {
            reader.problem(path + str(".builtin"), tr("names no built-in profile (\"%1\")").arg(id));

            return;
        }
    } else if (out.kind == OutputRecipe::ProfileRef::eKindFile) {
        reader.string(o, "name", path + str(".name"), &out.name);
        reader.string(o, "sha256", path + str(".sha256"), &out.sha256);
        out.sha256 = out.sha256.toLower();
        const QByteArray hex = out.sha256.toLatin1();
        const bool isHex = (hex.size() == 64) && std::all_of(hex.begin(), hex.end(), [](char c) {
                               return ((c >= '0') && (c <= '9')) || ((c >= 'a') && (c <= 'f'));
                           });
        if (!out.sha256.isEmpty() && !isHex) {
            reader.problem(path + str(".sha256"), tr("is not a SHA-256 in hex"));

            return;
        }
    }
    if (reader.count() == before) {
        *ref = out;
    }
}

void
addCheck(std::vector<OutputRecipe::Check>* checks,
         OutputRecipe::Check::Level level,
         OutputRecipe::Check::Code code,
         const char* field,
         const QString& message)
{
    checks->push_back(OutputRecipe::Check { level, code, str(field), message });
}

} // namespace

OutputRecipe::ProfileRef
OutputRecipe::ProfileRef::none()
{
    return ProfileRef();
}

OutputRecipe::ProfileRef
OutputRecipe::ProfileRef::fromBuiltin(IccProfile::Builtin which)
{
    ProfileRef ref;
    ref.kind = eKindBuiltin;
    ref.builtin = which;

    return ref;
}

OutputRecipe::ProfileRef
OutputRecipe::ProfileRef::fromFile(const QString& fileName, const QString& sha)
{
    ProfileRef ref;
    ref.kind = eKindFile;
    ref.name = fileName;
    ref.sha256 = sha.toLower();

    return ref;
}

OutputRecipe::ProfileRef
OutputRecipe::ProfileRef::fromProfile(const IccProfile& profile, const QString& fileName)
{
    return fromFile(fileName, profile.sha256Hex());
}

OutputRecipe::ProfileRef
OutputRecipe::ProfileRef::picture()
{
    ProfileRef ref;
    ref.kind = eKindPicture;

    return ref;
}

OutputRecipe::ProfileRef
OutputRecipe::ProfileRef::sameAsProof()
{
    ProfileRef ref;
    ref.kind = eKindProof;

    return ref;
}

bool
OutputRecipe::ProfileRef::operator==(const ProfileRef& other) const
{
    if (kind != other.kind) {
        return false;
    }
    if (kind == eKindBuiltin) {
        return builtin == other.builtin;
    }
    if (kind == eKindFile) {
        return (name == other.name) && (sha256 == other.sha256);
    }

    return true;
}

QString
OutputRecipe::ProfileRef::displayName() const
{
    switch (kind) {
    case eKindNone:
        return tr("None");
    case eKindBuiltin:
        return OutputRecipe::builtinLabel(builtin);
    case eKindFile:
        return name.isEmpty() ? sha256.left(12) : name;
    case eKindPicture:
        return tr("Picture's Own Space");
    case eKindProof:
        return tr("Same as Proof Profile");
    }

    return QString();
}

OutputRecipe::OutputRecipe()
    : revision(0)
    , sizeMode(eSizePrint)
    , printWidth(8.)
    , printHeight(12.)
    , printUnit(eUnitInch)
    , ppi(300.)
    , longEdge(2048)
    , fileProfile(ProfileRef::fromBuiltin(IccProfile::eBuiltinSRGB))
    , proofProfile()
    , fileType(eFileJpeg)
    , quality(95)
    , bitDepth(8)
    , proofIntent(eIntentRelative)
    , proofBlackPointCompensation(true)
    , fileIntent(eIntentRelative)
    , fileBlackPointCompensation(true)
    , simulatePaperWhite(true)
    , simulateInkBlack(true)
    , embedProfile(true)
    , allowProofProfileAsFileProfile(false)
{
}

bool
OutputRecipe::fromJson(const QByteArray& json, OutputRecipe* recipe, std::vector<Problem>* problems)
{
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError) {
        if (problems) {
            problems->push_back(Problem { QString(), tr("not valid JSON: %1 at byte %2").arg(error.errorString()).arg(error.offset) });
        }

        return false;
    }
    if (!doc.isObject()) {
        if (problems) {
            problems->push_back(Problem { QString(), tr("not a JSON object") });
        }

        return false;
    }

    return fromJsonObject(doc.object(), recipe, problems);
}

bool
OutputRecipe::fromJsonObject(const QJsonObject& root, OutputRecipe* recipe, std::vector<Problem>* problems)
{
    Reader reader(problems);
    const QJsonValue format = root.value(str("format"));
    if (format.toString() != str(kFormat)) {
        reader.problem(str("format"), tr("is not \"%1\"").arg(str(kFormat)));

        return false;
    }
    int version = 0;
    reader.integer(root, "version", str("version"), &version);
    if (version < 1) {
        reader.problem(str("version"), tr("is missing or not a format version"));

        return false;
    }
    if (version > kFormatVersion) {
        reader.problem(str("version"), tr("is %1, written by a newer version, which reads up to %2").arg(version).arg(int(kFormatVersion)));

        return false;
    }

    OutputRecipe r;
    r._source = root;
    reader.string(root, "id", str("id"), &r.id);
    if (r.id.isEmpty()) {
        reader.problem(str("id"), tr("is missing"));

        return false;
    }
    reader.integer(root, "revision", str("revision"), &r.revision);
    reader.string(root, "name", str("name"), &r.name);
    reader.string(root, "notes", str("notes"), &r.notes);

    const QJsonObject size = reader.object(root, "size", str("size"));
    reader.choice(size, "mode", str("size.mode"), sizeModeId, 3, &r.sizeMode);
    reader.number(size, "width", str("size.width"), &r.printWidth);
    reader.number(size, "height", str("size.height"), &r.printHeight);
    reader.choice(size, "unit", str("size.unit"), unitIdOf, 2, &r.printUnit);
    reader.number(size, "ppi", str("size.ppi"), &r.ppi);
    reader.integer(size, "longEdge", str("size.longEdge"), &r.longEdge);

    const QJsonObject file = reader.object(root, "file", str("file"));
    profileFromJson(reader, file, str("file.profile"), &r.fileProfile);
    reader.choice(file, "type", str("file.type"), fileTypeIdOf, 3, &r.fileType);
    reader.integer(file, "quality", str("file.quality"), &r.quality);
    reader.integer(file, "bitDepth", str("file.bitDepth"), &r.bitDepth);
    reader.choice(file, "intent", str("file.intent"), intentIdOf, 4, &r.fileIntent);
    reader.boolean(file, "blackPointCompensation", str("file.blackPointCompensation"), &r.fileBlackPointCompensation);
    reader.boolean(file, "embedProfile", str("file.embedProfile"), &r.embedProfile);

    const QJsonObject proof = reader.object(root, "proof", str("proof"));
    profileFromJson(reader, proof, str("proof.profile"), &r.proofProfile);
    reader.choice(proof, "intent", str("proof.intent"), intentIdOf, 4, &r.proofIntent);
    reader.boolean(proof, "blackPointCompensation", str("proof.blackPointCompensation"), &r.proofBlackPointCompensation);
    reader.boolean(proof, "simulatePaperWhite", str("proof.simulatePaperWhite"), &r.simulatePaperWhite);
    reader.boolean(proof, "simulateInkBlack", str("proof.simulateInkBlack"), &r.simulateInkBlack);

    reader.boolean(root, "allowProofProfileAsFileProfile", str("allowProofProfileAsFileProfile"), &r.allowProofProfileAsFileProfile);

    const QJsonObject picture = reader.object(root, "picture", str("picture"));
    reader.string(picture, "display", str("picture.display"), &r.pictureDisplay);
    reader.string(picture, "view", str("picture.view"), &r.pictureView);

    *recipe = r;

    return true;
}

QJsonObject
OutputRecipe::toJsonObject() const
{
    QJsonObject size;
    size.insert(str("mode"), str(sizeModeId(sizeMode)));
    size.insert(str("width"), printWidth);
    size.insert(str("height"), printHeight);
    size.insert(str("unit"), str(unitId(printUnit)));
    size.insert(str("ppi"), ppi);
    size.insert(str("longEdge"), longEdge);

    QJsonObject file;
    file.insert(str("profile"), profileToJson(fileProfile));
    file.insert(str("type"), str(fileTypeId(fileType)));
    file.insert(str("quality"), quality);
    file.insert(str("bitDepth"), bitDepth);
    file.insert(str("intent"), str(intentId(fileIntent)));
    file.insert(str("blackPointCompensation"), fileBlackPointCompensation);
    file.insert(str("embedProfile"), embedProfile);

    QJsonObject proof;
    proof.insert(str("profile"), profileToJson(proofProfile));
    proof.insert(str("intent"), str(intentId(proofIntent)));
    proof.insert(str("blackPointCompensation"), proofBlackPointCompensation);
    proof.insert(str("simulatePaperWhite"), simulatePaperWhite);
    proof.insert(str("simulateInkBlack"), simulateInkBlack);

    QJsonObject picture;
    picture.insert(str("display"), pictureDisplay);
    picture.insert(str("view"), pictureView);

    QJsonObject root;
    root.insert(str("format"), str(kFormat));
    root.insert(str("version"), int(kFormatVersion));
    root.insert(str("id"), id);
    root.insert(str("revision"), revision);
    root.insert(str("name"), name);
    root.insert(str("notes"), notes);
    root.insert(str("size"), size);
    root.insert(str("file"), file);
    root.insert(str("proof"), proof);
    root.insert(str("allowProofProfileAsFileProfile"), allowProofProfileAsFileProfile);
    root.insert(str("picture"), picture);

    return mergeUnknown(_source, root);
}

QByteArray
OutputRecipe::toJson() const
{
    return QJsonDocument(toJsonObject()).toJson(QJsonDocument::Indented);
}

QByteArray
OutputRecipe::contentHash() const
{
    OutputRecipe content = *this;
    content._source = QJsonObject();
    QJsonObject o = content.toJsonObject();
    o.remove(str("id"));
    o.remove(str("revision"));
    o.remove(str("name"));
    o.remove(str("notes"));
    QJsonObject size = o.value(str("size")).toObject();
    if (sizeMode != eSizePrint) {
        size.remove(str("width"));
        size.remove(str("height"));
        size.remove(str("unit"));
    }
    if (sizeMode != eSizeLongEdge) {
        size.remove(str("longEdge"));
    }
    o.insert(str("size"), size);
    if (fileType != eFileJpeg) {
        QJsonObject file = o.value(str("file")).toObject();
        file.remove(str("quality"));
        o.insert(str("file"), file);
    }

    return QCryptographicHash::hash(QJsonDocument(o).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256);
}

OutputRecipe::ResolvedSize
OutputRecipe::resolveSize(int pictureWidth, int pictureHeight) const
{
    ResolvedSize out;
    if ((pictureWidth <= 0) || (pictureHeight <= 0)) {
        return out;
    }
    const bool ppiValid = (ppi > 0.) && std::isfinite(ppi);
    const bool landscape = pictureWidth >= pictureHeight;
    const double picLong = std::max(pictureWidth, pictureHeight);
    const double picShort = std::min(pictureWidth, pictureHeight);
    out.ppi = ppiValid ? ppi : 0.;

    double scale = 1.;
    double printLong = 0.;
    double printShort = 0.;
    switch (sizeMode) {
    case eSizePrint: {
        if (!ppiValid || !(printWidth > 0.) || !(printHeight > 0.) || !std::isfinite(printWidth) || !std::isfinite(printHeight)) {
            return out;
        }
        printLong = std::max(printWidth, printHeight);
        printShort = std::min(printWidth, printHeight);
        const double perInch = unitsPerInch(printUnit);
        scale = std::min(printLong / perInch * ppi / picLong, printShort / perInch * ppi / picShort);
        break;
    }
    case eSizeLongEdge:
        if (longEdge <= 0) {
            return out;
        }
        scale = longEdge / picLong;
        break;
    case eSizeFull:
        break;
    }

    const int outLong = std::max(1, static_cast<int>(std::lround(picLong * scale)));
    const int outShort = std::max(1, static_cast<int>(std::lround(picShort * scale)));
    out.valid = true;
    out.width = landscape ? outLong : outShort;
    out.height = landscape ? outShort : outLong;
    out.sourcePpi = out.ppi / scale;
    // Rounding to whole pixels alone must not count as enlarging.
    out.upscaled = scale > 1. + 1e-9;
    if (sizeMode == eSizePrint) {
        const double perInch = unitsPerInch(printUnit);
        const double imageLong = outLong / ppi * perInch;
        const double imageShort = outShort / ppi * perInch;
        out.printWidth = landscape ? printLong : printShort;
        out.printHeight = landscape ? printShort : printLong;
        out.imageWidth = landscape ? imageLong : imageShort;
        out.imageHeight = landscape ? imageShort : imageLong;
        out.borderWidth = std::max(0., out.printWidth - out.imageWidth);
        out.borderHeight = std::max(0., out.printHeight - out.imageHeight);
    }

    return out;
}

std::vector<OutputRecipe::Check>
OutputRecipe::validate() const
{
    std::vector<Check> checks;
    if (name.trimmed().isEmpty()) {
        addCheck(&checks, Check::eLevelError, Check::eCodeNoName, "name", tr("The recipe has no name."));
    }
    if (id.isEmpty()) {
        addCheck(&checks, Check::eLevelError, Check::eCodeNoId, "id", tr("The recipe has no ID."));
    }
    if (!(ppi > 0.) || !(ppi <= kMaxPpi)) {
        addCheck(&checks, Check::eLevelError, Check::eCodeBadPpi, "ppi", tr("The ppi must be above 0 and at most %1.").arg(kMaxPpi));
    }
    if (sizeMode == eSizePrint) {
        const double maxSide = kMaxPrintInches * unitsPerInch(printUnit);
        if (!(printWidth > 0.) || !(printHeight > 0.) || !(printWidth <= maxSide) || !(printHeight <= maxSide)) {
            addCheck(&checks, Check::eLevelError, Check::eCodeBadPrintSize, "printSize", tr("The print width and height must be above 0 and at most %1 %2.").arg(maxSide).arg(str(unitId(printUnit))));
        }
    } else if (sizeMode == eSizeLongEdge) {
        if ((longEdge < 1) || (longEdge > kMaxLongEdge)) {
            addCheck(&checks, Check::eLevelError, Check::eCodeBadLongEdge, "longEdge", tr("The long edge must be 1 to %1 pixels.").arg(kMaxLongEdge));
        }
    }
    if ((fileType == eFileJpeg) && ((quality < 1) || (quality > 100))) {
        addCheck(&checks, Check::eLevelError, Check::eCodeBadQuality, "quality", tr("The JPEG quality must be 1 to 100."));
    }
    const bool depthOk = (bitDepth == 8) || ((bitDepth == 16) && (fileType != eFileJpeg));
    if (!depthOk) {
        addCheck(&checks, Check::eLevelError, Check::eCodeBadBitDepth, "bitDepth",
                 (fileType == eFileJpeg) ? tr("A JPEG file is 8 bits.") : tr("The bit depth must be 8 or 16."));
    }

    switch (fileProfile.kind) {
    case ProfileRef::eKindNone:
        addCheck(&checks, Check::eLevelError, Check::eCodeNoFileProfile, "fileProfile", tr("The recipe has no file profile."));
        break;
    case ProfileRef::eKindProof:
        if (!allowProofProfileAsFileProfile) {
            addCheck(&checks, Check::eLevelError, Check::eCodeProofAsFileNotAllowed, "fileProfile",
                     tr("The file profile is the proof profile, but Allow Proof Profile As File Profile is off."));
        } else if (proofProfile.kind == ProfileRef::eKindNone) {
            addCheck(&checks, Check::eLevelWarning, Check::eCodeFileProfileNeedsProof, "fileProfile",
                     tr("Choose your paper's profile: the file is converted to it, so the recipe cannot export until then."));
        }
        break;
    case ProfileRef::eKindFile:
        if (fileProfile.name.isEmpty() && fileProfile.sha256.isEmpty()) {
            addCheck(&checks, Check::eLevelError, Check::eCodeBadProfileRef, "fileProfile", tr("The file profile names no file."));
        }
        break;
    case ProfileRef::eKindBuiltin:
    case ProfileRef::eKindPicture:
        break;
    }

    switch (proofProfile.kind) {
    case ProfileRef::eKindNone:
        if (fileProfile.kind != ProfileRef::eKindProof) {
            addCheck(&checks, Check::eLevelNote, Check::eCodeNoProofProfile, "proofProfile",
                     tr("Choose your paper's profile to proof; the proof is off until then."));
        }
        break;
    case ProfileRef::eKindPicture:
    case ProfileRef::eKindProof:
        addCheck(&checks, Check::eLevelError, Check::eCodeBadProofProfileKind, "proofProfile", tr("The proof profile must be an ICC profile."));
        break;
    case ProfileRef::eKindFile:
        if (proofProfile.name.isEmpty() && proofProfile.sha256.isEmpty()) {
            addCheck(&checks, Check::eLevelError, Check::eCodeBadProfileRef, "proofProfile", tr("The proof profile names no file."));
        }
        break;
    case ProfileRef::eKindBuiltin:
        break;
    }

    if (pictureDisplay.isEmpty() && !pictureView.isEmpty()) {
        addCheck(&checks, Check::eLevelError, Check::eCodeViewWithoutDisplay, "pictureView", tr("A picture view needs a picture display."));
    }

    return checks;
}

bool
OutputRecipe::hasErrors(const std::vector<Check>& checks)
{
    return std::any_of(checks.begin(), checks.end(), [](const Check& c) { return c.level == Check::eLevelError; });
}

OutputRecipe::ProfileRef
OutputRecipe::effectiveFileProfile() const
{
    return (fileProfile.kind == ProfileRef::eKindProof) ? proofProfile : fileProfile;
}

OutputRecipe
OutputRecipe::duplicate(const QString& newName) const
{
    OutputRecipe copy = *this;
    copy.id = newId();
    copy.revision = 0;
    copy.name = newName;

    return copy;
}

QString
OutputRecipe::newId()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

bool
OutputRecipe::isShippedId(const QString& candidate)
{
    for (const char* shippedId : { kIdWeb, kIdLabSrgb, kIdLabAdobe, kIdFineArt, kIdMaster }) {
        if (candidate == str(shippedId)) {
            return true;
        }
    }

    return false;
}

std::vector<OutputRecipe>
OutputRecipe::shippedRecipes()
{
    std::vector<OutputRecipe> out;

    OutputRecipe web;
    web.id = str(kIdWeb);
    web.name = tr("Web");
    web.notes = tr("An sRGB JPEG for screens and the web, 2048 pixels on its long edge.");
    web.sizeMode = eSizeLongEdge;
    web.longEdge = 2048;
    web.quality = 90;
    out.push_back(web);

    OutputRecipe labSrgb;
    labSrgb.id = str(kIdLabSrgb);
    labSrgb.name = tr("Lab Print (sRGB)");
    labSrgb.notes = tr("An sRGB JPEG for a photo lab. Choose the lab's paper profile to proof it.");
    out.push_back(labSrgb);

    OutputRecipe labAdobe = labSrgb;
    labAdobe.id = str(kIdLabAdobe);
    labAdobe.name = tr("Lab Print (Adobe RGB)");
    labAdobe.notes = tr("An Adobe RGB compatible JPEG for a lab that asks for Adobe RGB. Choose the lab's paper profile to proof it.");
    labAdobe.fileProfile = ProfileRef::fromBuiltin(IccProfile::eBuiltinAdobeRgb);
    out.push_back(labAdobe);

    OutputRecipe fineArt;
    fineArt.id = str(kIdFineArt);
    fineArt.name = tr("Fine Art Printer (Paper Profile)");
    fineArt.notes = tr("A 16-bit TIFF converted to the paper's own profile, for a printer that asks for files in it.");
    fineArt.fileType = eFileTiff;
    fineArt.bitDepth = 16;
    fineArt.fileProfile = ProfileRef::sameAsProof();
    fineArt.allowProofProfileAsFileProfile = true;
    out.push_back(fineArt);

    OutputRecipe master;
    master.id = str(kIdMaster);
    master.name = tr("Full Size Master");
    master.notes = tr("A 16-bit TIFF in the picture's own colour space at its own size, for archiving.");
    master.sizeMode = eSizeFull;
    master.fileType = eFileTiff;
    master.bitDepth = 16;
    master.fileProfile = ProfileRef::picture();
    out.push_back(master);

    return out;
}

OutputRecipe
OutputRecipe::shippedRecipe(const QString& wanted, bool* found)
{
    for (const OutputRecipe& r : shippedRecipes()) {
        if (r.id == wanted) {
            *found = true;

            return r;
        }
    }
    *found = false;

    return OutputRecipe();
}

const char*
OutputRecipe::fileTypeId(FileType type)
{
    switch (type) {
    case eFileJpeg:
        return "jpeg";
    case eFileTiff:
        return "tiff";
    case eFilePng:
        return "png";
    }

    return "jpeg";
}

const char*
OutputRecipe::fileTypeExtension(FileType type)
{
    switch (type) {
    case eFileJpeg:
        return "jpg";
    case eFileTiff:
        return "tif";
    case eFilePng:
        return "png";
    }

    return "jpg";
}

QString
OutputRecipe::fileTypeLabel(FileType type)
{
    switch (type) {
    case eFileJpeg:
        return tr("JPEG");
    case eFileTiff:
        return tr("TIFF");
    case eFilePng:
        return tr("PNG");
    }

    return QString();
}

const char*
OutputRecipe::intentId(Intent intent)
{
    switch (intent) {
    case eIntentPerceptual:
        return "perceptual";
    case eIntentRelative:
        return "relative";
    case eIntentSaturation:
        return "saturation";
    case eIntentAbsolute:
        return "absolute";
    }

    return "relative";
}

QString
OutputRecipe::intentLabel(Intent intent)
{
    switch (intent) {
    case eIntentPerceptual:
        return tr("Perceptual");
    case eIntentRelative:
        return tr("Relative Colorimetric");
    case eIntentSaturation:
        return tr("Saturation");
    case eIntentAbsolute:
        return tr("Absolute Colorimetric");
    }

    return QString();
}

const char*
OutputRecipe::builtinId(IccProfile::Builtin which)
{
    switch (which) {
    case IccProfile::eBuiltinSRGB:
        return "sRGB";
    case IccProfile::eBuiltinAdobeRgb:
        return "adobeRGBCompatible";
    case IccProfile::eBuiltinDisplayP3:
        return "displayP3";
    }

    return "sRGB";
}

QString
OutputRecipe::builtinLabel(IccProfile::Builtin which)
{
    switch (which) {
    case IccProfile::eBuiltinSRGB:
        return tr("sRGB");
    case IccProfile::eBuiltinAdobeRgb:
        return tr("Adobe RGB (1998) compatible");
    case IccProfile::eBuiltinDisplayP3:
        return tr("Display P3");
    }

    return QString();
}

bool
OutputRecipe::builtinFromId(const QString& candidate, IccProfile::Builtin* which)
{
    for (IccProfile::Builtin b : { IccProfile::eBuiltinSRGB, IccProfile::eBuiltinAdobeRgb, IccProfile::eBuiltinDisplayP3 }) {
        if (candidate == str(builtinId(b))) {
            *which = b;

            return true;
        }
    }

    return false;
}

double
OutputRecipe::unitsPerInch(PrintUnit unit)
{
    return (unit == eUnitCentimetre) ? 2.54 : 1.;
}

const char*
OutputRecipe::unitId(PrintUnit unit)
{
    return (unit == eUnitCentimetre) ? "cm" : "in";
}

NATRON_NAMESPACE_EXIT
