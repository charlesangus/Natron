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

#include <gtest/gtest.h>

#include <algorithm>
#include <set>
#include <string>
#include <vector>

#include <QJsonDocument>
#include <QJsonObject>

#include "Engine/Output/OutputRecipe.h"

NATRON_NAMESPACE_USING

namespace {

OutputRecipe
printRecipe(double width, double height, double ppi)
{
    OutputRecipe r;
    r.id = OutputRecipe::newId();
    r.name = QString::fromLatin1("Print");
    r.sizeMode = OutputRecipe::eSizePrint;
    r.printWidth = width;
    r.printHeight = height;
    r.ppi = ppi;

    return r;
}

std::string
problemsText(const std::vector<OutputRecipe::Problem>& problems)
{
    std::string text;
    for (const OutputRecipe::Problem& p : problems) {
        text += p.field.toStdString() + ": " + p.message.toStdString() + "\n";
    }

    return text;
}

} // namespace

TEST(OutputRecipe, JsonRoundTripKeepsEveryField)
{
    OutputRecipe r = printRecipe(30., 40., 254.);
    r.revision = 7;
    r.notes = QString::fromUtf8("Matte paper \xc3\xa9");
    r.printUnit = OutputRecipe::eUnitCentimetre;
    r.fileProfile = OutputRecipe::ProfileRef::fromBuiltin(IccProfile::eBuiltinAdobeRgb);
    r.proofProfile = OutputRecipe::ProfileRef::fromFile(QString::fromLatin1("Paper.icc"), QString(64, QLatin1Char('a')));
    r.fileType = OutputRecipe::eFileTiff;
    r.bitDepth = 16;
    r.quality = 80;
    r.proofIntent = OutputRecipe::eIntentPerceptual;
    r.fileIntent = OutputRecipe::eIntentAbsolute;
    r.proofBlackPointCompensation = false;
    r.fileBlackPointCompensation = false;
    r.simulatePaperWhite = false;
    r.simulateInkBlack = false;
    r.embedProfile = false;
    r.allowProofProfileAsFileProfile = true;
    r.pictureDisplay = QString::fromLatin1("sRGB - Display");
    r.pictureView = QString::fromLatin1("ACES 1.0 - SDR Video");

    OutputRecipe back;
    std::vector<OutputRecipe::Problem> problems;
    ASSERT_TRUE(OutputRecipe::fromJson(r.toJson(), &back, &problems)) << problemsText(problems);
    EXPECT_TRUE(problems.empty()) << problemsText(problems);
    EXPECT_EQ(r.id, back.id);
    EXPECT_EQ(7, back.revision);
    EXPECT_EQ(r.name, back.name);
    EXPECT_EQ(r.notes, back.notes);
    EXPECT_EQ(OutputRecipe::eUnitCentimetre, back.printUnit);
    EXPECT_DOUBLE_EQ(30., back.printWidth);
    EXPECT_DOUBLE_EQ(40., back.printHeight);
    EXPECT_DOUBLE_EQ(254., back.ppi);
    EXPECT_TRUE(back.fileProfile == r.fileProfile);
    EXPECT_TRUE(back.proofProfile == r.proofProfile);
    EXPECT_EQ(OutputRecipe::eFileTiff, back.fileType);
    EXPECT_EQ(16, back.bitDepth);
    EXPECT_EQ(80, back.quality);
    EXPECT_EQ(OutputRecipe::eIntentPerceptual, back.proofIntent);
    EXPECT_EQ(OutputRecipe::eIntentAbsolute, back.fileIntent);
    EXPECT_FALSE(back.proofBlackPointCompensation);
    EXPECT_FALSE(back.fileBlackPointCompensation);
    EXPECT_FALSE(back.simulatePaperWhite);
    EXPECT_FALSE(back.simulateInkBlack);
    EXPECT_FALSE(back.embedProfile);
    EXPECT_TRUE(back.allowProofProfileAsFileProfile);
    EXPECT_EQ(r.pictureDisplay, back.pictureDisplay);
    EXPECT_EQ(r.pictureView, back.pictureView);
    EXPECT_EQ(r.contentHash(), back.contentHash());
    EXPECT_EQ(r.toJson(), back.toJson());
}

TEST(OutputRecipe, UnknownFieldsAreWrittenBack)
{
    QJsonObject root = printRecipe(12., 18., 300.).toJsonObject();
    QJsonObject future;
    future.insert(QString::fromLatin1("amount"), 0.5);
    root.insert(QString::fromLatin1("outputSharpening"), future);
    QJsonObject size = root.value(QString::fromLatin1("size")).toObject();
    size.insert(QString::fromLatin1("bleed"), 0.125);
    root.insert(QString::fromLatin1("size"), size);

    OutputRecipe r;
    std::vector<OutputRecipe::Problem> problems;
    ASSERT_TRUE(OutputRecipe::fromJson(QJsonDocument(root).toJson(), &r, &problems)) << problemsText(problems);
    EXPECT_TRUE(problems.empty()) << problemsText(problems);

    r.quality = 70;
    r.fileProfile = OutputRecipe::ProfileRef::fromBuiltin(IccProfile::eBuiltinDisplayP3);
    const QJsonObject written = QJsonDocument::fromJson(r.toJson()).object();
    EXPECT_DOUBLE_EQ(0.5, written.value(QString::fromLatin1("outputSharpening")).toObject().value(QString::fromLatin1("amount")).toDouble());
    const QJsonObject writtenSize = written.value(QString::fromLatin1("size")).toObject();
    EXPECT_DOUBLE_EQ(0.125, writtenSize.value(QString::fromLatin1("bleed")).toDouble());
    EXPECT_DOUBLE_EQ(12., writtenSize.value(QString::fromLatin1("width")).toDouble());
    EXPECT_EQ(70, written.value(QString::fromLatin1("file")).toObject().value(QString::fromLatin1("quality")).toInt());

    // Known fields come from the model, so the old profile's keys do not survive a change of kind.
    r.fileProfile = OutputRecipe::ProfileRef::fromFile(QString::fromLatin1("A.icc"), QString(64, QLatin1Char('b')));
    OutputRecipe again;
    ASSERT_TRUE(OutputRecipe::fromJson(r.toJson(), &again, 0));
    again.fileProfile = OutputRecipe::ProfileRef::fromBuiltin(IccProfile::eBuiltinSRGB);
    const QJsonObject profile = QJsonDocument::fromJson(again.toJson()).object().value(QString::fromLatin1("file")).toObject().value(QString::fromLatin1("profile")).toObject();
    EXPECT_FALSE(profile.contains(QString::fromLatin1("sha256")));
    EXPECT_FALSE(profile.contains(QString::fromLatin1("name")));
}

TEST(OutputRecipe, DamagedInputReportsProblems)
{
    const char* const unreadable[] = {
        "",
        "{",
        "[1, 2]",
        "not json at all",
        "{\"format\": \"something.else\", \"version\": 1, \"id\": \"x\"}",
        "{\"format\": \"natron.outputRecipe\", \"id\": \"x\"}",
        "{\"format\": \"natron.outputRecipe\", \"version\": 99, \"id\": \"x\"}",
        "{\"format\": \"natron.outputRecipe\", \"version\": 1}",
        "{\"format\": \"natron.outputRecipe\", \"version\": \"one\", \"id\": \"x\"}",
    };
    for (const char* text : unreadable) {
        OutputRecipe r;
        std::vector<OutputRecipe::Problem> problems;
        EXPECT_FALSE(OutputRecipe::fromJson(QByteArray(text), &r, &problems)) << text;
        EXPECT_FALSE(problems.empty()) << text;
    }

    const QByteArray badFields(
        "{\"format\": \"natron.outputRecipe\", \"version\": 1, \"id\": \"x\", \"name\": 5,"
        " \"size\": {\"mode\": \"poster\", \"width\": \"wide\", \"ppi\": null},"
        " \"file\": {\"profile\": {\"kind\": \"builtin\", \"builtin\": \"nope\"}, \"quality\": 9.5, \"type\": []},"
        " \"proof\": {\"profile\": {\"kind\": \"file\", \"sha256\": \"xyz\"}, \"simulatePaperWhite\": \"yes\"},"
        " \"picture\": 3}");
    OutputRecipe r;
    std::vector<OutputRecipe::Problem> problems;
    ASSERT_TRUE(OutputRecipe::fromJson(badFields, &r, &problems));
    std::set<std::string> fields;
    for (const OutputRecipe::Problem& p : problems) {
        fields.insert(p.field.toStdString());
        EXPECT_FALSE(p.message.isEmpty());
    }
    for (const char* field : { "name", "size.mode", "size.width", "size.ppi", "file.profile.builtin", "file.quality",
                               "file.type", "proof.profile.sha256", "proof.simulatePaperWhite", "picture" }) {
        EXPECT_EQ(1u, fields.count(field)) << field << "\n"
                                           << problemsText(problems);
    }
    const OutputRecipe defaults;
    EXPECT_EQ(defaults.sizeMode, r.sizeMode);
    EXPECT_EQ(defaults.quality, r.quality);
    EXPECT_TRUE(r.fileProfile == defaults.fileProfile);
    EXPECT_TRUE(r.proofProfile == defaults.proofProfile);
}

TEST(OutputRecipe, PrintSizeFitsEitherOrientation)
{
    const int pictures[][2] = { { 6000, 4000 }, { 4000, 6000 } };
    const double prints[][2] = { { 12., 18. }, { 18., 12. } };
    for (const auto& picture : pictures) {
        for (const auto& print : prints) {
            const OutputRecipe::ResolvedSize s = printRecipe(print[0], print[1], 300.).resolveSize(picture[0], picture[1]);
            ASSERT_TRUE(s.valid);
            const bool landscape = picture[0] > picture[1];
            EXPECT_EQ(landscape ? 5400 : 3600, s.width);
            EXPECT_EQ(landscape ? 3600 : 5400, s.height);
            EXPECT_DOUBLE_EQ(300., s.ppi);
            EXPECT_NEAR(6000. / 18., s.sourcePpi, 1e-9);
            EXPECT_FALSE(s.upscaled);
            EXPECT_NEAR(0., s.borderWidth, 1e-9);
            EXPECT_NEAR(0., s.borderHeight, 1e-9);
            EXPECT_DOUBLE_EQ(landscape ? 18. : 12., s.printWidth);
        }
    }
}

TEST(OutputRecipe, SquarePictureReportsItsBorder)
{
    const OutputRecipe::ResolvedSize s = printRecipe(12., 18., 300.).resolveSize(3000, 3000);
    ASSERT_TRUE(s.valid);
    EXPECT_EQ(3600, s.width);
    EXPECT_EQ(3600, s.height);
    EXPECT_TRUE(s.upscaled);
    EXPECT_NEAR(250., s.sourcePpi, 1e-9);
    EXPECT_DOUBLE_EQ(12., s.imageWidth);
    EXPECT_DOUBLE_EQ(12., s.imageHeight);
    EXPECT_NEAR(6., s.borderWidth + s.borderHeight, 1e-9);
    EXPECT_NEAR(0., std::min(s.borderWidth, s.borderHeight), 1e-9);
}

TEST(OutputRecipe, CentimetresLongEdgeAndFullSize)
{
    OutputRecipe cm = printRecipe(2.54 * 12., 2.54 * 18., 300.);
    cm.printUnit = OutputRecipe::eUnitCentimetre;
    const OutputRecipe::ResolvedSize fromCm = cm.resolveSize(6000, 4000);
    EXPECT_EQ(5400, fromCm.width);
    EXPECT_EQ(3600, fromCm.height);

    OutputRecipe web = printRecipe(1., 1., 72.);
    web.sizeMode = OutputRecipe::eSizeLongEdge;
    web.longEdge = 2048;
    const OutputRecipe::ResolvedSize portrait = web.resolveSize(4000, 6000);
    EXPECT_EQ(1365, portrait.width);
    EXPECT_EQ(2048, portrait.height);
    EXPECT_FALSE(portrait.upscaled);
    EXPECT_TRUE(web.resolveSize(1000, 500).upscaled);

    OutputRecipe full = web;
    full.sizeMode = OutputRecipe::eSizeFull;
    const OutputRecipe::ResolvedSize same = full.resolveSize(4321, 1234);
    EXPECT_EQ(4321, same.width);
    EXPECT_EQ(1234, same.height);
    EXPECT_FALSE(same.upscaled);

    EXPECT_FALSE(printRecipe(12., 18., 300.).resolveSize(0, 100).valid);
    EXPECT_FALSE(printRecipe(0., 18., 300.).resolveSize(100, 100).valid);
    EXPECT_FALSE(printRecipe(12., 18., 0.).resolveSize(100, 100).valid);
}

TEST(OutputRecipe, ShippedRecipesValidate)
{
    const std::vector<OutputRecipe> shipped = OutputRecipe::shippedRecipes();
    ASSERT_EQ(5u, shipped.size());
    std::set<QString> ids;
    for (const OutputRecipe& r : shipped) {
        const std::vector<OutputRecipe::Check> checks = r.validate();
        std::string text;
        for (const OutputRecipe::Check& c : checks) {
            text += c.message.toStdString() + "\n";
        }
        EXPECT_FALSE(OutputRecipe::hasErrors(checks)) << r.name.toStdString() << "\n"
                                                      << text;
        EXPECT_TRUE(r.isShipped());
        ids.insert(r.id);
        bool found = false;
        EXPECT_EQ(r.contentHash(), OutputRecipe::shippedRecipe(r.id, &found).contentHash());
        EXPECT_TRUE(found);
    }
    EXPECT_EQ(5u, ids.size());
    EXPECT_EQ(shipped[0].id, OutputRecipe::shippedRecipes()[0].id);
    EXPECT_FALSE(OutputRecipe::isShippedId(OutputRecipe::newId()));
}

TEST(OutputRecipe, ValidateFindsStructuralErrors)
{
    OutputRecipe r = printRecipe(12., 18., 300.);
    EXPECT_FALSE(OutputRecipe::hasErrors(r.validate()));

    OutputRecipe jpeg16 = r;
    jpeg16.bitDepth = 16;
    EXPECT_TRUE(OutputRecipe::hasErrors(jpeg16.validate()));

    OutputRecipe proofAsFile = r;
    proofAsFile.fileProfile = OutputRecipe::ProfileRef::sameAsProof();
    EXPECT_TRUE(OutputRecipe::hasErrors(proofAsFile.validate()));
    proofAsFile.allowProofProfileAsFileProfile = true;
    EXPECT_FALSE(OutputRecipe::hasErrors(proofAsFile.validate()));

    OutputRecipe noFile = r;
    noFile.fileProfile = OutputRecipe::ProfileRef::none();
    EXPECT_TRUE(OutputRecipe::hasErrors(noFile.validate()));

    OutputRecipe unnamed = r;
    unnamed.name = QString::fromLatin1("  ");
    EXPECT_TRUE(OutputRecipe::hasErrors(unnamed.validate()));

    OutputRecipe perceptual = r;
    perceptual.fileIntent = OutputRecipe::eIntentPerceptual;
    EXPECT_FALSE(perceptual.effectiveFileBlackPointCompensation());
    perceptual.simulateInkBlack = false;
    EXPECT_TRUE(perceptual.effectiveSimulateInkBlack());
}

TEST(OutputRecipe, ContentHashIgnoresIdentity)
{
    OutputRecipe a = printRecipe(12., 18., 300.);
    OutputRecipe b = a.duplicate(QString::fromLatin1("Other"));
    b.revision = 4;
    b.notes = QString::fromLatin1("notes");
    EXPECT_NE(a.id, b.id);
    EXPECT_EQ(0, a.duplicate(QString::fromLatin1("X")).revision);
    EXPECT_EQ(a.contentHash(), b.contentHash());
    b.quality = 50;
    EXPECT_NE(a.contentHash(), b.contentHash());
}

TEST(OutputRecipe, ContentHashIgnoresFieldsTheModeDoesNotUse)
{
    const OutputRecipe print = printRecipe(12., 18., 300.);
    OutputRecipe otherEdge = print;
    otherEdge.longEdge = print.longEdge + 1;
    EXPECT_EQ(print.contentHash(), otherEdge.contentHash());
    otherEdge.printWidth = 13.;
    EXPECT_NE(print.contentHash(), otherEdge.contentHash());

    OutputRecipe web = print;
    web.sizeMode = OutputRecipe::eSizeLongEdge;
    OutputRecipe otherPrint = web;
    otherPrint.printWidth = 20.;
    otherPrint.printUnit = OutputRecipe::eUnitCentimetre;
    EXPECT_EQ(web.contentHash(), otherPrint.contentHash());
    otherPrint.longEdge = web.longEdge + 1;
    EXPECT_NE(web.contentHash(), otherPrint.contentHash());

    OutputRecipe tiff = print;
    tiff.fileType = OutputRecipe::eFileTiff;
    OutputRecipe otherQuality = tiff;
    otherQuality.quality = 50;
    EXPECT_EQ(tiff.contentHash(), otherQuality.contentHash());
}

TEST(OutputRecipe, PpiMattersOnlyForPrintSize)
{
    OutputRecipe r = printRecipe(12., 18., 0.);
    EXPECT_FALSE(r.resolveSize(6000, 4000).valid);
    r.sizeMode = OutputRecipe::eSizeLongEdge;
    r.longEdge = 2048;
    const OutputRecipe::ResolvedSize edge = r.resolveSize(6000, 4000);
    ASSERT_TRUE(edge.valid);
    EXPECT_EQ(2048, edge.width);
    EXPECT_DOUBLE_EQ(0., edge.ppi);
    EXPECT_DOUBLE_EQ(0., edge.sourcePpi);
    r.sizeMode = OutputRecipe::eSizeFull;
    EXPECT_TRUE(r.resolveSize(6000, 4000).valid);
}
