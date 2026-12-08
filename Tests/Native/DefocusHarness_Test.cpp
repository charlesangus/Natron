/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include "Global/Macros.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <ostream>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QString>
#include <QtGlobal>

#include "BaseTest.h"

#include "Engine/Nodes/Filter/ZDefocus.h"

#include "DefocusReference/AnalyticScene.h"
#include "DefocusReference/DefocusMetric.h"
#include "DefocusReference/NiiklCandidate.h"
#include "DefocusReference/Scenes.h"
#include "DefocusReference/ZDefocusCandidate.h"

NATRON_NAMESPACE_USING

using namespace DefocusReference;

namespace {

const std::uint64_t kSeed = 1;
const int kCropSize = 256;
const char* const kVariantEnvironment = "NATRON_ZDEFOCUS_ENGINE_VARIANT";
const char* const kGapRelativeEnvironment = "NATRON_ZDEFOCUS_GROUP_GAP_REL";
const char* const kGapPixelsEnvironment = "NATRON_ZDEFOCUS_GROUP_GAP_PX";
const int kLayerCounts[] = { 8, 16, 32 };
const int kGroupedLayerCounts[] = { 8, 16, 32, 64 };

/**
 * One candidate configuration: ZDefocus with knob overrides and an engine variant (empty for the
 * shipping engine), or the scatter engine at its settings.
 **/
struct CandidateConfig {
    std::string engine;
    std::string name;
    std::string variant;
    // The grouped variant's gap, as the environment spells it; empty when unset.
    std::string gapRelative;
    std::string gapPixels;
    std::vector<ZDefocusKnobOverride> overrides;
    NiiklSettings niikl;
};

const std::vector<std::string>&
engineVariants()
{
    static const std::vector<std::string> variants = { "hard", "additive", "populated" };

    return variants;
}

std::string
zdefocusConfigName(const std::string& variant,
                   int layers)
{
    return (variant.empty() ? std::string() : variant + "-") + "layers" + std::to_string(layers);
}

std::vector<CandidateConfig>
joined(std::vector<CandidateConfig> a,
       const std::vector<CandidateConfig>& b)
{
    a.insert(a.end(), b.begin(), b.end());

    return a;
}

CandidateConfig
zdefocusConfig(const std::string& variant,
               const std::string& label,
               int layers)
{
    CandidateConfig c;

    c.engine = "zdefocus";
    c.name = zdefocusConfigName(label, layers);
    c.variant = variant;
    c.overrides.push_back(zdefocusKnobOverride(kZDefocusParamLayers, std::vector<double>(1, (double)layers)));

    return c;
}

std::vector<CandidateConfig>
zdefocusConfigs(const std::string& variant)
{
    std::vector<CandidateConfig> configs;

    for (int layers : kLayerCounts) {
        configs.push_back(zdefocusConfig(variant, variant, layers));
    }

    return configs;
}

/**
 * The grouped variant's gaps: two fractions of the larger blur radius, and two fixed gaps in
 * full-size pixels. At 512 wide the grouped scenes' slices are 1 to 3.5 px of radius apart at 8
 * layers, and the smallest gap between an occluder and what it hides is aliasedEdge's, from
 * -4.3 px in front of the focus to 3.9 px behind it: 3 px groups neighbouring slices from the
 * coarsest count on, and 6 px groups as widely as it can while that card still occludes.
 **/
struct GroupGap {
    std::string label;
    std::string relative;
    std::string pixels;
};

const std::vector<GroupGap>&
groupGaps()
{
    static const std::vector<GroupGap> gaps = {
        { "grouped-rel0.25", "0.25", std::string() },
        { "grouped-rel0.35", "0.35", std::string() },
        { "grouped-px3", std::string(), "3" },
        { "grouped-px6", std::string(), "6" },
    };

    return gaps;
}

// The grouped variant at every gap and at 8 to 64 layers.
std::vector<CandidateConfig>
groupedOnlyConfigs()
{
    std::vector<CandidateConfig> configs;

    for (const GroupGap& gap : groupGaps()) {
        for (int layers : kGroupedLayerCounts) {
            CandidateConfig c = zdefocusConfig("grouped", gap.label, layers);
            c.gapRelative = gap.relative;
            c.gapPixels = gap.pixels;
            configs.push_back(c);
        }
    }

    return configs;
}

// The shipping engine and additive compositing at 8 to 64 layers, then the grouped variant.
std::vector<CandidateConfig>
groupedConfigs()
{
    std::vector<CandidateConfig> configs;

    for (const std::string& variant : { std::string(), std::string("additive") }) {
        for (int layers : kGroupedLayerCounts) {
            configs.push_back(zdefocusConfig(variant, variant, layers));
        }
    }

    return joined(configs, groupedOnlyConfigs());
}

const std::vector<std::string>&
groupedSceneNames()
{
    static const std::vector<std::string> names = { "grazingFloor", "aliasedEdge", "blurFgSharpBg", "eclipsedBokeh" };

    return names;
}

std::vector<CandidateConfig>
candidateConfigs()
{
    std::vector<CandidateConfig> configs = zdefocusConfigs(std::string());

    for (NiiklEdgeMode edge : { NiiklEdgeMode::Unmix, NiiklEdgeMode::Snap, NiiklEdgeMode::Off }) {
        for (bool fill : { true, false }) {
            for (bool positionNormal : { false, true }) {
                CandidateConfig c;
                c.engine = "niikl";
                c.niikl.edgeMode = edge;
                c.niikl.fill = fill;
                c.niikl.positionNormal = positionNormal;
                c.name = describe(c.niikl);
                configs.push_back(c);
            }
        }
    }
    CandidateConfig fast;
    fast.engine = "niikl";
    fast.niikl.splitOcclusionEdges = false;
    fast.name = describe(fast.niikl);
    configs.push_back(fast);

    return configs;
}

// Every engine variant at every layer count, without the shipping engine's configurations.
std::vector<CandidateConfig>
variantConfigs()
{
    std::vector<CandidateConfig> configs;

    for (const std::string& variant : engineVariants()) {
        const std::vector<CandidateConfig> v = zdefocusConfigs(variant);
        configs.insert(configs.end(), v.begin(), v.end());
    }

    return configs;
}

struct HarnessRow {
    std::string scene;
    std::string engine;
    std::string config;
    DefocusScore score;
    MaskedScore disc;
    double seconds = 0.;
};

void
setEnvironment(const char* name,
               const std::string& value)
{
    if (value.empty()) {
        qunsetenv(name);
    } else {
        qputenv(name, QByteArray(value.c_str()));
    }
}

// Sets the engine variant and its gap for the renders that follow, and clears them when it goes.
class ScopedEngineVariant {
public:
    explicit ScopedEngineVariant(const CandidateConfig& c)
    {
        setEnvironment(kVariantEnvironment, c.variant);
        setEnvironment(kGapRelativeEnvironment, c.gapRelative);
        setEnvironment(kGapPixelsEnvironment, c.gapPixels);
    }

    ~ScopedEngineVariant()
    {
        qunsetenv(kVariantEnvironment);
        qunsetenv(kGapRelativeEnvironment);
        qunsetenv(kGapPixelsEnvironment);
    }
};

class DefocusHarnessTest
    : public BaseTest {
protected:
    /**
     * Scores each of `configs` on every scene, or on `scenes` when not empty, at width x height
     * against a thin-lens truth of `samples` per pixel. With a non-empty `reportDir`, writes each
     * scene's truth and each candidate's result and difference there as crops around the edge band.
     **/
    std::vector<HarnessRow> run(int width,
                                int height,
                                int samples,
                                const std::vector<CandidateConfig>& configs,
                                const std::string& reportDir,
                                const std::vector<std::string>& scenes = std::vector<std::string>())
    {
        std::vector<HarnessRow> rows;
        ZDefocusCandidate zdefocus(getApp());
        std::string prepareError;

        // The nodes are made here so that no timed render pays for creating them.
        EXPECT_TRUE(zdefocus.prepare(&prepareError)) << prepareError;

        for (const std::string& name : scenes.empty() ? fixtureSceneNames() : scenes) {
            const FixtureScene f = makeFixtureScene(name, width, height);
            const PinholeImage pinhole = f.scene.renderPinhole(f.pinhole);
            const std::vector<float> truth = f.scene.renderThinLens(samples, kSeed);
            const std::vector<unsigned char> band = edgeBand(f.scene.camera, pinhole.depth);
            const std::vector<unsigned char> discs = eclipsedDiscMask(f.scene, pinhole.depth, f.nearDepth);
            int cx, cy;
            edgeBandCentre(width, height, band, &cx, &cy);
            std::string error;
            if (!reportDir.empty()) {
                EXPECT_TRUE(writeCrop(reportDir + "/" + name + "-truth.exr", width, height, truth, cx, cy, kCropSize, &error)) << error;
                EXPECT_TRUE(writeCrop(reportDir + "/" + name + "-pinhole.exr", width, height, pinhole.rgba, cx, cy, kCropSize, &error)) << error;
            }
            for (const CandidateConfig& c : configs) {
                std::vector<float> result;
                bool ok = false;
                const auto start = std::chrono::steady_clock::now();
                if (c.engine == "zdefocus") {
                    const ScopedEngineVariant variant(c);
                    ok = zdefocus.render(f.scene.camera, pinhole, c.overrides, &result, &error);
                } else {
                    ok = runNiiklDefocus(f.scene.camera, pinhole, c.niikl, &result, &error);
                }
                const auto end = std::chrono::steady_clock::now();
                EXPECT_TRUE(ok) << name << " " << c.engine << " " << c.name << ": " << error;
                if (!ok) {
                    continue;
                }
                HarnessRow row;
                row.scene = name;
                row.engine = c.engine;
                row.config = c.name;
                row.score = scoreDefocus(width, height, truth, result, band);
                row.disc = scoreMasked(width, height, truth, result, discs);
                row.seconds = std::chrono::duration<double>(end - start).count();
                rows.push_back(row);
                if (!reportDir.empty()) {
                    const std::string stem = reportDir + "/" + name + "-" + c.engine + "-" + c.name;
                    EXPECT_TRUE(writeCrop(stem + ".exr", width, height, result, cx, cy, kCropSize, &error)) << error;
                    EXPECT_TRUE(writeCrop(stem + "-diff.exr", width, height, differenceImage(truth, result), cx, cy, kCropSize, &error)) << error;
                }
            }
        }

        return rows;
    }
};

// Each suite is a ctest entry of its own, so the diagnosis gets a timeout of its own.
class DefocusHarnessDiagnosisTest
    : public DefocusHarnessTest {
};

std::string
formatNumber(double v)
{
    char buffer[32];

    std::snprintf(buffer, sizeof(buffer), "%.5g", v);

    return buffer;
}

// A masked score's figure, or n/a when the scene has no eclipsed discs.
std::string
formatDisc(const MaskedScore& disc,
           double v)
{
    return (disc.pixels > 0) ? formatNumber(v) : std::string("n/a");
}

void
writeCsv(std::ostream& out,
         const std::vector<HarnessRow>& rows)
{
    out << "scene,engine,config,rmse,edge_rmse,halo,hole,edge_pixels,eclipsed_disc_rmse,eclipsed_disc_halo,eclipsed_disc_hole,eclipsed_disc_pixels,seconds\n";
    for (const HarnessRow& r : rows) {
        out << r.scene << "," << r.engine << "," << r.config << "," << formatNumber(r.score.rmse) << "," << formatNumber(r.score.edgeRmse) << ","
            << formatNumber(r.score.halo) << "," << formatNumber(r.score.hole) << "," << r.score.edgePixels << "," << formatDisc(r.disc, r.disc.rmse) << ","
            << formatDisc(r.disc, r.disc.halo) << "," << formatDisc(r.disc, r.disc.hole) << "," << r.disc.pixels << "," << formatNumber(r.seconds) << "\n";
    }
}

const HarnessRow*
findRow(const std::vector<HarnessRow>& rows,
        const std::string& scene,
        const std::string& config)
{
    for (const HarnessRow& r : rows) {
        if ((r.scene == scene) && (r.engine == "zdefocus") && (r.config == config)) {
            return &r;
        }
    }

    return nullptr;
}

/**
 * The shipping engine and each variant at 8, 16 and 32 layers: edge RMSE, eclipsed-disc RMSE,
 * and whether the edge RMSE rises with the layer count.
 **/
void
writeVariantMarkdown(std::ostream& out,
                     const std::vector<HarnessRow>& rows)
{
    std::vector<std::string> variants(1, std::string());

    variants.insert(variants.end(), engineVariants().begin(), engineVariants().end());
    out << "\n## Layer-count variants\n\n";
    out << "Edge RMSE and eclipsed-disc RMSE of ZDefocus at 8, 16 and 32 layers; \"rises\" is yes when the edge RMSE grows from 8 to 16 or from 16 to 32.\n\n";
    out << "| Scene | Variant | Edge 8 | Edge 16 | Edge 32 | Rises | Disc 8 | Disc 16 | Disc 32 |\n";
    out << "|---|---|---:|---:|---:|---|---:|---:|---:|\n";
    for (const std::string& scene : fixtureSceneNames()) {
        for (const std::string& variant : variants) {
            std::vector<const HarnessRow*> found;
            for (int layers : kLayerCounts) {
                found.push_back(findRow(rows, scene, zdefocusConfigName(variant, layers)));
            }
            if (!found[0] || !found[1] || !found[2]) {
                continue;
            }
            const bool rises = (found[1]->score.edgeRmse > found[0]->score.edgeRmse) || (found[2]->score.edgeRmse > found[1]->score.edgeRmse);
            out << "| " << scene << " | " << (variant.empty() ? std::string("shipping") : variant);
            for (const HarnessRow* r : found) {
                out << " | " << formatNumber(r->score.edgeRmse);
            }
            out << " | " << (rises ? "yes" : "no");
            for (const HarnessRow* r : found) {
                out << " | " << formatDisc(r->disc, r->disc.rmse);
            }
            out << " |\n";
        }
    }
}

/**
 * The grouped run: per scene and configuration, the edge RMSE and the eclipsed-disc halo at 8,
 * 16, 32 and 64 layers.
 **/
void
writeGroupedMarkdown(std::ostream& out,
                     const std::vector<HarnessRow>& rows,
                     int width,
                     int height,
                     int samples)
{
    std::vector<std::string> labels = { std::string(), std::string("additive") };

    for (const GroupGap& gap : groupGaps()) {
        labels.push_back(gap.label);
    }
    out << "# Grouped occlusion\n\n";
    out << width << "x" << height << ", " << samples << " thin-lens samples per pixel, seed " << kSeed << ".\n\n";
    out << "| Scene | Config | Edge 8 | Edge 16 | Edge 32 | Edge 64 | Disc halo 8 | Disc halo 16 | Disc halo 32 | Disc halo 64 |\n";
    out << "|---|---|---:|---:|---:|---:|---:|---:|---:|---:|\n";
    for (const std::string& scene : groupedSceneNames()) {
        for (const std::string& label : labels) {
            std::vector<const HarnessRow*> found;
            for (int layers : kGroupedLayerCounts) {
                const HarnessRow* r = findRow(rows, scene, zdefocusConfigName(label, layers));
                if (r) {
                    found.push_back(r);
                }
            }
            if (found.size() != sizeof(kGroupedLayerCounts) / sizeof(kGroupedLayerCounts[0])) {
                continue;
            }
            out << "| " << scene << " | " << (label.empty() ? std::string("shipping") : label);
            for (const HarnessRow* r : found) {
                out << " | " << formatNumber(r->score.edgeRmse);
            }
            for (const HarnessRow* r : found) {
                out << " | " << formatDisc(r->disc, r->disc.halo);
            }
            out << " |\n";
        }
    }
}

// A table per scene, then the edge RMSE each scatter configuration gains from position and normal.
void
writeMarkdown(std::ostream& out,
              const std::vector<HarnessRow>& rows,
              int width,
              int height,
              int samples)
{
    std::map<std::string, double> edgeByKey;

    out << "# Defocus harness results\n\n";
    out << width << "x" << height << ", " << samples << " thin-lens samples per pixel, seed " << kSeed << ".\n";
    for (const std::string& scene : fixtureSceneNames()) {
        out << "\n## " << scene << "\n\n";
        out << "| Engine | Config | RMSE | Edge RMSE | Halo | Hole | Disc RMSE | Disc halo | Disc hole | Seconds |\n";
        out << "|---|---|---|---|---|---|---|---|---|---|\n";
        for (const HarnessRow& r : rows) {
            if (r.scene != scene) {
                continue;
            }
            out << "| " << r.engine << " | " << r.config << " | " << formatNumber(r.score.rmse) << " | " << formatNumber(r.score.edgeRmse) << " | "
                << formatNumber(r.score.halo) << " | " << formatNumber(r.score.hole) << " | " << formatDisc(r.disc, r.disc.rmse) << " | "
                << formatDisc(r.disc, r.disc.halo) << " | " << formatDisc(r.disc, r.disc.hole) << " | " << formatNumber(r.seconds) << " |\n";
            edgeByKey[r.scene + "/" + r.config] = r.score.edgeRmse;
        }
    }
    writeVariantMarkdown(out, rows);
    bool anyScatter = false;
    for (const HarnessRow& r : rows) {
        anyScatter = anyScatter || (r.engine == "niikl");
    }
    if (!anyScatter) {
        return;
    }
    out << "\n## Position and normal\n\n";
    out << "Edge RMSE with position and normal minus without; negative means they help.\n\n";
    out << "| Scene | Config | Without | With | Difference |\n";
    out << "|---|---|---|---|---|\n";
    for (const std::string& scene : fixtureSceneNames()) {
        for (const CandidateConfig& c : candidateConfigs()) {
            if ((c.engine != "niikl") || !c.niikl.positionNormal) {
                continue;
            }
            NiiklSettings without = c.niikl;
            without.positionNormal = false;
            const auto a = edgeByKey.find(scene + "/" + describe(without));
            const auto b = edgeByKey.find(scene + "/" + c.name);
            if ((a == edgeByKey.end()) || (b == edgeByKey.end())) {
                continue;
            }
            out << "| " << scene << " | " << describe(without) << " | " << formatNumber(a->second) << " | " << formatNumber(b->second) << " | "
                << formatNumber(b->second - a->second) << " |\n";
        }
    }
} // writeMarkdown

void
expectFinite(const std::vector<HarnessRow>& rows)
{
    for (const HarnessRow& r : rows) {
        const std::string what = r.scene + " " + r.engine + " " + r.config;
        EXPECT_TRUE(std::isfinite(r.score.rmse)) << what;
        EXPECT_TRUE(std::isfinite(r.score.edgeRmse)) << what;
        EXPECT_TRUE(std::isfinite(r.score.halo)) << what;
        EXPECT_TRUE(std::isfinite(r.score.hole)) << what;
        EXPECT_GT(r.score.edgePixels, 0) << what;
        EXPECT_TRUE(std::isfinite(r.disc.rmse)) << what;
        EXPECT_TRUE(std::isfinite(r.disc.halo)) << what;
        EXPECT_TRUE(std::isfinite(r.disc.hole)) << what;
    }
}

} // namespace

// Every scene through every candidate configuration and engine variant, small and noisy, gives
// finite scores, and the reframed eclipsedBokeh has discs for its eclipsed-disc score.
TEST_F(DefocusHarnessTest, Smoke)
{
    const std::vector<CandidateConfig> configs = joined(joined(candidateConfigs(), variantConfigs()), groupedOnlyConfigs());
    const std::vector<HarnessRow> rows = run(64, 36, 16, configs, std::string());

    EXPECT_EQ(fixtureSceneNames().size() * configs.size(), rows.size());
    expectFinite(rows);
    const HarnessRow* eclipsed = findRow(rows, "eclipsedBokeh", zdefocusConfigName(std::string(), 16));
    ASSERT_TRUE(eclipsed != nullptr);
    EXPECT_GT(eclipsed->disc.pixels, 0);
}

// With NATRON_DEFOCUS_HARNESS_REPORT set to a directory, the full-size run, its CSV, its tables
// and its crops; otherwise nothing.
TEST_F(DefocusHarnessTest, FullReport)
{
    const char* dir = std::getenv("NATRON_DEFOCUS_HARNESS_REPORT");

    if (!dir || !*dir) {
        return;
    }
    const std::string reportDir(dir);
    ASSERT_TRUE(QDir().mkpath(QString::fromUtf8(dir))) << reportDir;
    const int width = 512;
    const int height = 288;
    const int samples = 256;
    const std::vector<HarnessRow> rows = run(width, height, samples, joined(candidateConfigs(), variantConfigs()), reportDir);

    expectFinite(rows);
    std::ofstream csv(reportDir + "/results.csv");
    writeCsv(csv, rows);
    std::ofstream md(reportDir + "/results.md");
    writeMarkdown(md, rows, width, height, samples);
}

/**
 * ZDefocus and its engine variants at 8, 16 and 32 layers on every scene, at a size the remote
 * gate's ctest timeout holds, which cannot pass the report directory: the CSV and the tables go
 * to standard output, which `ctest -V` keeps in its log.
 **/
TEST_F(DefocusHarnessDiagnosisTest, LayerVariants)
{
    const int width = 256;
    const int height = 144;
    const int samples = 64;
    const std::vector<HarnessRow> rows = run(width, height, samples, joined(zdefocusConfigs(std::string()), variantConfigs()), std::string());

    expectFinite(rows);
    std::ostringstream csv;
    std::ostringstream md;
    writeCsv(csv, rows);
    writeMarkdown(md, rows, width, height, samples);
    std::cout << "----- BEGIN defocus-diagnosis results.csv -----\n"
              << csv.str() << "----- END defocus-diagnosis results.csv -----\n";
    std::cout << "----- BEGIN defocus-diagnosis results.md -----\n"
              << md.str() << "----- END defocus-diagnosis results.md -----" << std::endl;
}

/**
 * The shipping engine, additive compositing and the grouped variant at each gap, at 8 to 64
 * layers on the scenes whose edge error grows with the layer count or that test real occlusion.
 * The CSV and the table go to standard output, as LayerVariants' do.
 **/
TEST_F(DefocusHarnessDiagnosisTest, GroupedOcclusion)
{
    const int width = 512;
    const int height = 288;
    const int samples = 64;
    const std::vector<CandidateConfig> configs = groupedConfigs();
    const std::vector<HarnessRow> rows = run(width, height, samples, configs, std::string(), groupedSceneNames());

    EXPECT_EQ(groupedSceneNames().size() * configs.size(), rows.size());
    expectFinite(rows);
    std::ostringstream csv;
    std::ostringstream md;
    writeCsv(csv, rows);
    writeGroupedMarkdown(md, rows, width, height, samples);
    std::cout << "----- BEGIN defocus-grouped results.csv -----\n"
              << csv.str() << "----- END defocus-grouped results.csv -----\n";
    std::cout << "----- BEGIN defocus-grouped results.md -----\n"
              << md.str() << "----- END defocus-grouped results.md -----" << std::endl;
}
