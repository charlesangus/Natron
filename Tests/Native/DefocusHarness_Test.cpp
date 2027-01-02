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
#include <limits>
#include <map>
#include <ostream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QString>

#include "BaseTest.h"

#include "Engine/Nodes/Filter/BokehKnobs.h"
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
const std::vector<int> kLayerCounts = { 8, 16, 32 };
const std::vector<int> kGroupedLayerCounts = { 8, 16, 32, 64 };

/**
 * One candidate configuration: ZDefocus with knob overrides, or the scatter engine at its
 * settings.
 **/
struct CandidateConfig {
    std::string engine;
    std::string name;
    std::vector<ZDefocusKnobOverride> overrides;
    NiiklSettings niikl;
};

std::string
zdefocusConfigName(int layers)
{
    return "layers" + std::to_string(layers);
}

std::vector<CandidateConfig>
joined(std::vector<CandidateConfig> a,
       const std::vector<CandidateConfig>& b)
{
    a.insert(a.end(), b.begin(), b.end());

    return a;
}

// ZDefocus at a fixed layer count with Edge Split and Fill Behind off, the gather alone.
CandidateConfig
zdefocusConfig(int layers)
{
    CandidateConfig c;

    c.engine = "zdefocus";
    c.name = zdefocusConfigName(layers);
    c.overrides.push_back(zdefocusKnobOverride(kZDefocusParamLayers, std::vector<double>(1, (double)layers)));
    c.overrides.push_back(zdefocusKnobOverride(kZDefocusParamEdgeSplit, std::string(kZDefocusParamEdgeSplitOff)));
    c.overrides.push_back(zdefocusKnobOverride(kZDefocusParamFillBehind, std::vector<double>(1, 0.)));

    return c;
}

// The name of a configuration at Edge Split Unmix and Fill Behind on, the node's defaults.
std::string
shippingConfigName(const std::string& layers)
{
    return layers + "-splitUnmix-fillOn";
}

// ZDefocus at a fixed layer count with the node's default Edge Split and Fill Behind.
CandidateConfig
shippingConfig(int layers)
{
    CandidateConfig c;

    c.engine = "zdefocus";
    c.name = shippingConfigName(zdefocusConfigName(layers));
    c.overrides.push_back(zdefocusKnobOverride(kZDefocusParamLayers, std::vector<double>(1, (double)layers)));

    return c;
}

std::string
autoConfigName(const char* step)
{
    return shippingConfigName(std::string("auto-") + step);
}

// ZDefocus at Auto layers with the Auto Layer Step `step`, otherwise at the node's defaults.
CandidateConfig
autoConfig(const char* step)
{
    CandidateConfig c;

    c.engine = "zdefocus";
    c.name = autoConfigName(step);
    c.overrides.push_back(zdefocusKnobOverride(kZDefocusParamAutoLayerStep, std::string(step)));

    return c;
}

std::vector<CandidateConfig>
autoConfigs()
{
    return { autoConfig(kZDefocusParamAutoLayerStepHybrid), autoConfig(kZDefocusParamAutoLayerStepAbsolute), autoConfig(kZDefocusParamAutoLayerStepRelative) };
}

std::vector<CandidateConfig>
zdefocusConfigs(const std::vector<int>& layerCounts)
{
    std::vector<CandidateConfig> configs;

    for (int layers : layerCounts) {
        configs.push_back(zdefocusConfig(layers));
    }

    return configs;
}

/**
 * ZDefocus at 16 layers with each Edge Split and Fill Behind but both off, which is
 * zdefocusConfig(16).
 **/
std::vector<CandidateConfig>
edgeSplitConfigs()
{
    std::vector<CandidateConfig> configs;
    const std::pair<const char*, const char*> modes[] = { { kZDefocusParamEdgeSplitOff, "Off" }, { kZDefocusParamEdgeSplitSnap, "Snap" }, { kZDefocusParamEdgeSplitUnmix, "Unmix" } };

    for (const std::pair<const char*, const char*>& mode : modes) {
        for (bool fill : { false, true }) {
            if ((std::string(mode.first) == kZDefocusParamEdgeSplitOff) && !fill) {
                continue;
            }
            CandidateConfig c = zdefocusConfig(16);
            c.name = zdefocusConfigName(16) + "-split" + mode.second + (fill ? "-fillOn" : "-fillOff");
            c.overrides.push_back(zdefocusKnobOverride(kZDefocusParamEdgeSplit, std::string(mode.first)));
            c.overrides.push_back(zdefocusKnobOverride(kZDefocusParamFillBehind, std::vector<double>(1, fill ? 1. : 0.)));
            configs.push_back(c);
        }
    }

    return configs;
}

// The scenes whose edge error grew with the layer count before slices grouped, or that test real
// occlusion.
const std::vector<std::string>&
groupedSceneNames()
{
    static const std::vector<std::string> names = { "grazingFloor", "aliasedEdge", "blurFgSharpBg", "eclipsedBokeh" };

    return names;
}

std::vector<CandidateConfig>
candidateConfigs()
{
    std::vector<CandidateConfig> configs = joined(joined(zdefocusConfigs(kLayerCounts), edgeSplitConfigs()), autoConfigs());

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

// The diagnosis runs too long for a gate, so it runs only when asked for.
bool
diagnosisRequested()
{
    const char* v = std::getenv("NATRON_DEFOCUS_DIAGNOSIS");

    return v && (std::string(v) == "1");
}

struct HarnessRow {
    std::string scene;
    std::string engine;
    std::string config;
    DefocusScore score;
    MaskedScore disc;
    double seconds = 0.;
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

class DefocusHarnessDiagnosisTest
    : public DefocusHarnessTest {
};

class DefocusHarnessBoundTest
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

// The edge RMSE at each of `layerCounts`, and whether it ever grows with the layer count.
bool
layerCountRow(const std::vector<HarnessRow>& rows,
              const std::string& scene,
              const std::vector<int>& layerCounts,
              std::vector<const HarnessRow*>* found,
              bool* rises)
{
    found->clear();
    *rises = false;
    for (int layers : layerCounts) {
        const HarnessRow* r = findRow(rows, scene, zdefocusConfigName(layers));
        if (!r) {
            return false;
        }
        *rises = *rises || (!found->empty() && (r->score.edgeRmse > found->back()->score.edgeRmse));
        found->push_back(r);
    }

    return true;
}

/**
 * ZDefocus at 8, 16 and 32 layers: edge RMSE, eclipsed-disc RMSE, and whether the edge RMSE rises
 * with the layer count.
 **/
void
writeLayerCountMarkdown(std::ostream& out,
                        const std::vector<HarnessRow>& rows)
{
    out << "\n## Layer counts\n\n";
    out << "Edge RMSE and eclipsed-disc RMSE of ZDefocus at 8, 16 and 32 layers; \"rises\" is yes when the edge RMSE grows from 8 to 16 or from 16 to 32.\n\n";
    out << "| Scene | Edge 8 | Edge 16 | Edge 32 | Rises | Disc 8 | Disc 16 | Disc 32 |\n";
    out << "|---|---:|---:|---:|---|---:|---:|---:|\n";
    for (const std::string& scene : fixtureSceneNames()) {
        std::vector<const HarnessRow*> found;
        bool rises = false;
        if (!layerCountRow(rows, scene, kLayerCounts, &found, &rises)) {
            continue;
        }
        out << "| " << scene;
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

// Per scene, the edge RMSE and the eclipsed-disc halo at 8, 16, 32 and 64 layers.
void
writeGroupedMarkdown(std::ostream& out,
                     const std::vector<HarnessRow>& rows,
                     int width,
                     int height,
                     int samples)
{
    out << "# Grouped occlusion\n\n";
    out << width << "x" << height << ", " << samples << " thin-lens samples per pixel, seed " << kSeed << ".\n\n";
    out << "| Scene | Edge 8 | Edge 16 | Edge 32 | Edge 64 | Disc halo 8 | Disc halo 16 | Disc halo 32 | Disc halo 64 |\n";
    out << "|---|---:|---:|---:|---:|---:|---:|---:|---:|\n";
    for (const std::string& scene : groupedSceneNames()) {
        std::vector<const HarnessRow*> found;
        bool rises = false;
        if (!layerCountRow(rows, scene, kGroupedLayerCounts, &found, &rises)) {
            continue;
        }
        out << "| " << scene;
        for (const HarnessRow* r : found) {
            out << " | " << formatNumber(r->score.edgeRmse);
        }
        for (const HarnessRow* r : found) {
            out << " | " << formatDisc(r->disc, r->disc.halo);
        }
        out << " |\n";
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
    writeLayerCountMarkdown(out, rows);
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

// Every scene through every candidate configuration, then ZDefocus at 64 layers, where neighbouring
// slices group, and with a cat-eye, whose lens path groups per channel, small and noisy, gives
// finite scores, and the reframed eclipsedBokeh has discs for its eclipsed-disc score.
TEST_F(DefocusHarnessTest, Smoke)
{
    CandidateConfig catEye = zdefocusConfig(64);
    catEye.name = "catEye-" + catEye.name;
    catEye.overrides.push_back(zdefocusKnobOverride(kBokehParamCatEye, std::vector<double>(1, 0.8)));
    const std::vector<CandidateConfig> configs = joined(candidateConfigs(), { zdefocusConfig(64), catEye });
    const std::vector<HarnessRow> rows = run(64, 36, 16, configs, std::string());

    EXPECT_EQ(fixtureSceneNames().size() * configs.size(), rows.size());
    expectFinite(rows);
    const HarnessRow* eclipsed = findRow(rows, "eclipsedBokeh", zdefocusConfigName(16));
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
    const std::vector<HarnessRow> rows = run(width, height, samples, candidateConfigs(), reportDir);

    expectFinite(rows);
    std::ofstream csv(reportDir + "/results.csv");
    writeCsv(csv, rows);
    std::ofstream md(reportDir + "/results.md");
    writeMarkdown(md, rows, width, height, samples);
}

/**
 * With NATRON_DEFOCUS_DIAGNOSIS=1, ZDefocus at 8, 16 and 32 layers on every scene, at a size a
 * ctest run holds, which cannot pass the report directory: the CSV and the tables go to standard
 * output, which `ctest -V` keeps in its log.
 **/
TEST_F(DefocusHarnessDiagnosisTest, LayerCounts)
{
    if (!diagnosisRequested()) {
        return;
    }
    const int width = 256;
    const int height = 144;
    const int samples = 64;
    const std::vector<HarnessRow> rows = run(width, height, samples, zdefocusConfigs(kLayerCounts), std::string());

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
 * With NATRON_DEFOCUS_DIAGNOSIS=1, ZDefocus at 8 to 64 layers on the grouped scenes at full size.
 * The CSV and the table go to standard output, as LayerCounts' do.
 **/
TEST_F(DefocusHarnessDiagnosisTest, GroupedOcclusion)
{
    if (!diagnosisRequested()) {
        return;
    }
    const int width = 512;
    const int height = 288;
    const int samples = 64;
    const std::vector<CandidateConfig> configs = zdefocusConfigs(kGroupedLayerCounts);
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

/**
 * ZDefocus at 16 layers with each Edge Split, with and without Fill Behind, and at Auto layers with
 * the node's defaults, on the grouped scenes and sharpFgBlurBg, when NATRON_DEFOCUS_DIAGNOSIS=1. The CSV and the tables go to standard output, as LayerCounts' do.
 **/
TEST_F(DefocusHarnessDiagnosisTest, EdgeSplitAndFill)
{
    if (!diagnosisRequested()) {
        return;
    }
    const int width = 256;
    const int height = 144;
    const int samples = 32;
    std::vector<std::string> scenes = groupedSceneNames();
    scenes.push_back("sharpFgBlurBg");
    const std::vector<CandidateConfig> configs = joined(joined({ zdefocusConfig(16) }, edgeSplitConfigs()), { autoConfig(kZDefocusParamAutoLayerStepHybrid) });
    const std::vector<HarnessRow> rows = run(width, height, samples, configs, std::string(), scenes);

    EXPECT_EQ(scenes.size() * configs.size(), rows.size());
    expectFinite(rows);
    std::ostringstream csv;
    std::ostringstream md;
    writeCsv(csv, rows);
    writeMarkdown(md, rows, width, height, samples);
    std::cout << "----- BEGIN defocus-edge-split results.csv -----\n"
              << csv.str() << "----- END defocus-edge-split results.csv -----\n";
    std::cout << "----- BEGIN defocus-edge-split results.md -----\n"
              << md.str() << "----- END defocus-edge-split results.md -----" << std::endl;
}

/**
 * On every scene, ZDefocus at Auto layers with the node's defaults scores an edge RMSE within 2% of
 * 64 fixed layers with the same Edge Split and Fill Behind, and within 7% of the best of 8, 16, 32
 * and 64, so that Auto never needs a layer count picked by hand. The best is not always the
 * densest: on a grazing floor the sparse counts put most pixels across two occlusion groups, and
 * the self-occlusion that brings happens to lie nearer the reference's partial occlusion than a
 * dense slicing does, so Auto is held to the dense slicing it stands in for and only loosely to a
 * sparse count's luck. With NATRON_DEFOCUS_DIAGNOSIS=1, and it prints its table as EdgeSplitAndFill does.
 **/
TEST_F(DefocusHarnessDiagnosisTest, AutoLayersMatchTheBestFixedCount)
{
    if (!diagnosisRequested()) {
        return;
    }
    const int width = 256;
    const int height = 144;
    const int samples = 32;
    std::vector<CandidateConfig> configs;
    for (int layers : kGroupedLayerCounts) {
        configs.push_back(shippingConfig(layers));
    }
    configs.push_back(autoConfig(kZDefocusParamAutoLayerStepHybrid));
    const std::vector<HarnessRow> rows = run(width, height, samples, configs, std::string());

    EXPECT_EQ(fixtureSceneNames().size() * configs.size(), rows.size());
    expectFinite(rows);
    for (const std::string& scene : fixtureSceneNames()) {
        const HarnessRow* autoRow = findRow(rows, scene, autoConfigName(kZDefocusParamAutoLayerStepHybrid));
        ASSERT_TRUE(autoRow != nullptr) << scene;
        double best = std::numeric_limits<double>::infinity();
        std::string bestName;
        double densest = std::numeric_limits<double>::infinity();
        for (int layers : kGroupedLayerCounts) {
            const HarnessRow* r = findRow(rows, scene, shippingConfigName(zdefocusConfigName(layers)));
            ASSERT_TRUE(r != nullptr) << scene << " " << layers;
            if (r->score.edgeRmse < best) {
                best = r->score.edgeRmse;
                bestName = r->config;
            }
            if (layers == kGroupedLayerCounts.back()) {
                densest = r->score.edgeRmse;
            }
        }
        EXPECT_LE(autoRow->score.edgeRmse, 1.02 * densest) << scene << ": " << kGroupedLayerCounts.back() << " fixed layers";
        EXPECT_LE(autoRow->score.edgeRmse, 1.07 * best) << scene << ": best fixed " << bestName;
    }
    std::ostringstream csv;
    writeCsv(csv, rows);
    std::cout << "----- BEGIN defocus-auto-layers results.csv -----\n"
              << csv.str() << "----- END defocus-auto-layers results.csv -----" << std::endl;
}

/**
 * The node's defaults, Auto layers at Hybrid with Edge Split Unmix and Fill Behind on, keep each
 * scene's edge RMSE within 5% of the value recorded when they were chosen, and below what the
 * fixed 16-layer gather without Edge Split or Fill Behind scored. It runs always, so every
 * gate checks the bound. It uses the 32 samples the recorded values were taken at, since another
 * count would shift them.
 **/
TEST_F(DefocusHarnessBoundTest, ShippedDefaultsStayWithinRecordedEdgeError)
{
    const int width = 256;
    const int height = 144;
    const int samples = 32;
    struct Bound {
        const char* scene;
        double recorded;
        double baseline;
    };
    const Bound bounds[] = {
        { "sharpFgBlurBg", 0.0479, 0.0631 },
        { "blurFgSharpBg", 0.0326, 0.0637 },
        { "aliasedEdge", 0.0287, 0.0379 },
        { "grazingFloor", 0.0426, 0. },
        { "highlightsBehindEdge", 0.1016, 0. },
        { "eclipsedBokeh", 0.0969, 0.1202 },
    };
    const CandidateConfig config = autoConfig(kZDefocusParamAutoLayerStepHybrid);
    const std::vector<HarnessRow> rows = run(width, height, samples, { config }, std::string());

    EXPECT_EQ(fixtureSceneNames().size(), rows.size());
    expectFinite(rows);
    for (const Bound& b : bounds) {
        const HarnessRow* r = findRow(rows, b.scene, config.name);
        ASSERT_TRUE(r != nullptr) << b.scene;
        EXPECT_LE(r->score.edgeRmse, 1.05 * b.recorded) << b.scene;
        if (b.baseline > 0.) {
            EXPECT_LT(r->score.edgeRmse, b.baseline) << b.scene << ": the fixed 16-layer gather";
        }
    }
    std::ostringstream csv;
    writeCsv(csv, rows);
    std::cout << "----- BEGIN defocus-bound results.csv -----\n"
              << csv.str() << "----- END defocus-bound results.csv -----" << std::endl;
}
