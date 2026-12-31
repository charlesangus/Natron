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

#include "Global/Macros.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Filter/BokehKernel.h"
#include "Engine/Nodes/Filter/LensAberration.h"
#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Nodes/Filter/TracedGpu.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/Prescription.h"
#include "Tests/Native/NativeGpuParity.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING

// zdefocus_round.slang against BokehKernel::quantised(), tracedQuantised(), runs() and
// lensCellCentre() on traced kernels drawn by the CPU's fromTracedExact().

namespace {

const char* const kGlassJson = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json";
const int kCapX = 40;
const int kCapY = 30;
// The halo the fixtures are cut to, as the engine cuts every traced kernel: uncut, a far outlying
// mesh vertex sizes the widest slot, and with it every slot's stride, past a device's storage
// buffer range.
const int kMaxHalo = 160;

Optics::GlassCatalogue*
glassCatalogue()
{
    static Optics::GlassCatalogue catalogue;
    static const bool loaded = [] {
        std::string error;
        const bool ok = catalogue.load(kGlassJson, &error);
        EXPECT_TRUE(ok) << error;

        return ok;
    }();

    return loaded ? &catalogue : nullptr;
}

std::shared_ptr<const LensTrace::LensTable>
doubleGauss(const Optics::PupilTerms& terms,
            bool draft)
{
    Optics::GlassCatalogue* catalogue = glassCatalogue();
    Optics::Prescription lens;
    if (!catalogue || !Optics::builtinLens("dgauss50", &lens)) {
        ADD_FAILURE() << "no dgauss50 or glass catalogue";

        return nullptr;
    }
    LensTrace::LensTableParams p;
    p.fNumber = 2.;
    if (draft) {
        p.focalLengthMm = 50.;
        p.focusDistanceMm = 5000.;
        p.fieldRadiusMm = 20.;
        p.colour = false;
        p.quality = LensTrace::LensTableQuality::Draft;
        p.terms = terms;
    } else {
        p.frontFootprint = true;
    }
    std::string error;
    std::shared_ptr<const LensTrace::LensTable> built = LensTrace::LensTable::build(lens, *catalogue, p, &error);
    EXPECT_TRUE(built != nullptr) << error;

    return built;
}

Optics::PupilTerms
rampPhase(double strength)
{
    const int n = 256;
    std::shared_ptr<std::vector<float>> image = std::make_shared<std::vector<float>>((std::size_t)n * n);
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            (*image)[(std::size_t)y * n + x] = (float)x / (float)(n - 1);
        }
    }
    Optics::PupilTerms terms;
    terms.phase.strength = strength;
    terms.phase.setImage(image, n, n, 11);

    return terms;
}

// The green channel's kernel at relative defocus u and field radius rho along +x, drawn by the spot
// mesh at rInf pixels of blur radius at infinity, before its weights are rounded.
BokehKernel
exactKernel(const LensTrace::LensTable& table,
            double u,
            double rho,
            double rInf)
{
    std::unique_ptr<LensTrace::KernelLookup> lookup(new LensTrace::KernelLookup());
    table.lookupAtAngle(u, rho, 1, 0., lookup.get());
    BokehTracedParams traced;
    traced.fieldX = 1.;
    traced.beyondFocus = u > 0.;
    traced.radiusAtInfinityX = rInf;
    traced.radiusAtInfinityY = rInf;
    traced.maxHaloX = kMaxHalo;
    traced.maxHaloY = kMaxHalo;
    const double r = std::abs(u) * rInf;

    return BokehKernel::fromTracedExact(*lookup, r, r, BokehShapeParams(), traced);
}

struct Fixture {
    std::string name;
    BokehKernel kernel;
};

// One row of three taps that every tracedQuantised() candidate rounds to 10/32, 10/32 and 1 of the
// peak: the merged run moves the spread past its bound, so no candidate is kept.
BokehKernel
allRejectedKernel()
{
    const float row[3] = { 0.3f, 0.31f, 1.f };

    return BokehKernel::fromImage(row, 3, 1, 1.5, 1.5);
}

// dgauss50, coma, cat-eye, Pupil Phase and on-axis spots, one wider than a workgroup's taps per row,
// a kernel tracedQuantised() leaves unrounded, the single tap, a lightless kernel, and a slot the
// host draws (haloX -1, no weights).
const std::vector<Fixture>&
fixtures()
{
    static const std::vector<Fixture> all = [] {
        std::vector<Fixture> out;
        const std::shared_ptr<const LensTrace::LensTable> plain = doubleGauss(Optics::PupilTerms(), true);
        Optics::PupilTerms comaTerms;
        comaTerms.coma = -0.8;
        const std::shared_ptr<const LensTrace::LensTable> coma = doubleGauss(comaTerms, true);
        const std::shared_ptr<const LensTrace::LensTable> phase = doubleGauss(rampPhase(1.), true);
        const std::shared_ptr<const LensTrace::LensTable> catEye = doubleGauss(Optics::PupilTerms(), false);
        if (!plain || !coma || !phase || !catEye) {
            return out;
        }
        out.push_back({ "dgauss50", exactKernel(*plain, -0.5, 0.3, 48.) });
        out.push_back({ "coma", exactKernel(*coma, -0.5, 0.7, 48.) });
        out.push_back({ "cat-eye", exactKernel(*catEye, -0.5, 1., 48.) });
        out.push_back({ "pupil phase", exactKernel(*phase, -0.5, 0., 48.) });
        out.push_back({ "dgauss50 wide", exactKernel(*plain, -0.5, 0.5, 320.) });
        out.push_back({ "near-symmetric", exactKernel(*plain, -0.5, 0., 48.) });
        out.push_back({ "all rejected", allRejectedKernel() });
        out.push_back({ "single tap", BokehKernel() });
        out.push_back({ "lightless", BokehKernel::lightless() });
        EXPECT_GT(2 * out[4].kernel.haloX() + 1, (int)TracedGpu::kRoundThreads) << "the wide fixture fits in a workgroup's row";

        return out;
    }();

    return all;
}

const uint32_t kSentinel = 0xDEADBEEFu;
const uint32_t kSlice = 4;

struct RoundJob {
    TracedGpu::RoundParams params;
    std::vector<uint32_t> words;
    // Per slot: the kernel's fixture, or -1 for the host's slot.
    std::vector<int> source;
    std::vector<bool> marked;
};

// The fixtures' dense slots after a cell mask that marks every slot but the second, with a host
// slot last; every run slot filled with kSentinel.
RoundJob
makeJob(uint32_t flags)
{
    RoundJob job;
    const std::vector<Fixture>& fx = fixtures();
    std::size_t maxTaps = 1;
    for (const Fixture& f : fx) {
        maxTaps = std::max(maxTaps, f.kernel.weights().size());
    }
    for (int i = 0; i < (int)fx.size(); ++i) {
        job.source.push_back(i);
    }
    job.source.push_back(-1);
    job.source.insert(job.source.begin() + 1, 0);
    TracedGpu::RoundParams& p = job.params;
    p.count = (uint32_t)job.source.size();
    p.flags = TracedGpu::kRoundSkipCells | flags;
    p.slice = kSlice;
    p.maskOffset = 0;
    p.slotOffset = (p.count + 3u) & ~3u;
    p.slotStride = TracedGpu::kSlotHeader + (uint32_t)maxTaps;
    p.runOffset = p.slotOffset + p.count * p.slotStride;
    p.runStride = TracedGpu::runStride(p.slotStride);
    p.capX = kCapX;
    p.capY = kCapY;
    p.choiceOffset = p.runOffset + p.count * p.runStride;
    job.words.assign((std::size_t)p.choiceOffset + 2u * (std::size_t)p.count, kSentinel);
    for (uint32_t k = 0; k < p.count; ++k) {
        const bool marked = k != 1;
        job.marked.push_back(marked);
        job.words[p.maskOffset + k] = std::bit_cast<uint32_t>(marked ? (float)(kSlice + 1) : (float)kSlice);
        const uint32_t slot = p.slotOffset + k * p.slotStride;
        if (job.source[k] < 0) {
            job.words[slot] = std::bit_cast<uint32_t>(-1.f);
            job.words[slot + 1] = std::bit_cast<uint32_t>(-1.f);
            continue;
        }
        const BokehKernel& kernel = fx[job.source[k]].kernel;
        job.words[slot] = std::bit_cast<uint32_t>((float)kernel.haloX());
        job.words[slot + 1] = std::bit_cast<uint32_t>((float)kernel.haloY());
        for (std::size_t i = 0; i < kernel.weights().size(); ++i) {
            job.words[slot + TracedGpu::kSlotHeader + i] = std::bit_cast<uint32_t>(kernel.weights()[i]);
        }
    }

    return job;
}

long
ulps(float a,
     float b)
{
    return std::labs((long)std::bit_cast<int32_t>(a) - (long)std::bit_cast<int32_t>(b));
}

// The moments and angular harmonics m = 2 .. 6 tracedQuantised() checks, of runs about (cx, cy).
struct RunMoments {
    double x = 0.;
    double y = 0.;
    double spread = 0.;
    std::complex<double> h[7];
    double reach[7] = {};
};

RunMoments
runMoments(const std::vector<BokehRun>& runs,
           const double* about = nullptr)
{
    RunMoments m;
    double sum = 0., mx = 0., my = 0., mrr = 0.;
    for (const BokehRun& r : runs) {
        for (int i = 0; i < r.length; ++i) {
            const double v = r.weight;
            const int dx = r.dx0 + i;
            sum += v;
            mx += v * dx;
            my += v * r.dy;
            mrr += v * ((double)dx * dx + (double)r.dy * r.dy);
        }
    }
    if (!(sum > 0.)) {
        return m;
    }
    m.x = mx / sum;
    m.y = my / sum;
    m.spread = mrr / sum - m.x * m.x - m.y * m.y;
    const double cx = about ? about[0] : m.x;
    const double cy = about ? about[1] : m.y;
    for (const BokehRun& r : runs) {
        for (int i = 0; i < r.length; ++i) {
            const std::complex<double> z((double)(r.dx0 + i) - cx, (double)r.dy - cy);
            std::complex<double> zm = z;
            double rm = std::abs(z);
            const double rr = rm;
            for (int k = 2; k <= 6; ++k) {
                zm *= z;
                rm *= rr;
                m.h[k] += (double)r.weight * zm / sum;
                m.reach[k] += (double)r.weight * rm / sum;
            }
        }
    }

    return m;
}

void
expectSameRuns(const std::vector<BokehRun>& got,
               const std::vector<BokehRun>& want,
               const std::string& what)
{
    ASSERT_EQ(got.size(), want.size()) << what;
    std::size_t shape = 0;
    std::size_t weight = 0;
    for (std::size_t r = 0; r < want.size(); ++r) {
        shape += (got[r].dy != want[r].dy) || (got[r].dx0 != want[r].dx0) || (got[r].length != want[r].length);
        weight += std::bit_cast<uint32_t>(got[r].weight) != std::bit_cast<uint32_t>(want[r].weight);
    }
    EXPECT_EQ(shape, 0u) << what << ": runs placed differently";
    EXPECT_EQ(weight, 0u) << what << ": run weights differ";
}

#ifdef NATRON_HAVE_GPU

bool
transfer(gpu::GpuRuntime& runtime,
         gpu::GpuBuffer& buffer,
         void* data,
         std::size_t bytes,
         bool toDevice)
{
    gpu::TimelineValue done;
    const gpu::HostRange range { data, bytes };
    gpu::GpuStatus s = toDevice ? runtime.upload(range, buffer, 0, done) : runtime.download(buffer, 0, range, done);
    if (s) {
        s = runtime.wait(done);
    }
    EXPECT_TRUE(bool(s)) << s.message;

    return bool(s);
}

bool
runRound(GpuParityRuntime& runtime,
         gpu::GpuKernelId kernel,
         RoundJob* job)
{
    gpu::GpuRuntime& vk = runtime.runtime();
    gpu::GpuBuffer* buffer = runtime.buffer(0, job->words.size());
    if (!buffer || !transfer(vk, *buffer, job->words.data(), job->words.size() * sizeof(uint32_t), true)) {
        return false;
    }
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    EXPECT_TRUE(bool(created)) << created.message;
    if (!created) {
        return false;
    }
    const gpu::GpuStatus dispatched = context->dispatch(kernel, { buffer }, job->params, { TracedGpu::kRoundThreads, job->params.count, 1 });
    EXPECT_TRUE(bool(dispatched)) << dispatched.message;
    if (!dispatched) {
        return false;
    }
    const gpu::GpuStatus submitted = context->submitAndWait();
    EXPECT_TRUE(bool(submitted)) << submitted.message;
    context.reset();

    return submitted && transfer(vk, *buffer, job->words.data(), job->words.size() * sizeof(uint32_t), false);
}

// Runs the job and checks what every variant must: the unmarked slot untouched, the host's slot
// left to the host. *slotRuns takes each marked kernel slot's runs, by slot.
bool
roundAndRead(GpuParityRuntime& runtime,
             gpu::GpuKernelId kernel,
             uint32_t flags,
             RoundJob* job,
             std::vector<TracedGpu::SlotRuns>* slotRuns)
{
    *job = makeJob(flags);
    if (job->source.size() < 3 || !runRound(runtime, kernel, job)) {
        return false;
    }
    const TracedGpu::RoundParams& p = job->params;
    slotRuns->assign(p.count, TracedGpu::SlotRuns());
    for (uint32_t k = 0; k < p.count; ++k) {
        const uint32_t runSlot = p.runOffset + k * p.runStride;
        if (!job->marked[k]) {
            std::size_t touched = 0;
            for (uint32_t i = 0; i < p.runStride; ++i) {
                touched += job->words[runSlot + i] != kSentinel;
            }
            EXPECT_EQ(touched, 0u) << "unmarked slot " << k << " was written";
            continue;
        }
        EXPECT_TRUE(TracedGpu::readSlotRuns(job->words.data(), job->words.size(), runSlot, &(*slotRuns)[k])) << "slot " << k;
        if (job->source[k] < 0) {
            EXPECT_TRUE((*slotRuns)[k].leftToHost) << "the host's slot";
        } else {
            EXPECT_FALSE((*slotRuns)[k].leftToHost) << fixtures()[job->source[k]].name;
            EXPECT_EQ(job->words[runSlot], runSlot + TracedGpu::kRunHeader) << fixtures()[job->source[k]].name;
        }
    }

    return true;
}

void
expectSameBounds(const TracedGpu::SlotRuns& got,
                 const LensCellCentre& want,
                 const std::string& what)
{
    EXPECT_EQ(got.loX, want.loX) << what;
    EXPECT_EQ(got.hiX, want.hiX) << what;
    EXPECT_EQ(got.loY, want.loY) << what;
    EXPECT_EQ(got.hiY, want.hiY) << what;
}

bool
hasFloat64(GpuParityRuntime& runtime)
{
    if (!runtime.runtime().device().info().shaderFloat64) {
        std::printf("the device lacks shaderFloat64: the double rounding is not checked\n");

        return false;
    }

    return true;
}

#endif // NATRON_HAVE_GPU

} // namespace

// In double the device's Fast rounding gives the CPU's runs bit for bit, and the centre
// lensCellCentre() gives them to a float ulp.
TEST(TracedRoundGpu, DoubleFastRoundingMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime) || !hasFloat64(*runtime)) {
        return;
    }
    RoundJob job;
    std::vector<TracedGpu::SlotRuns> slotRuns;
    ASSERT_TRUE(roundAndRead(*runtime, gpu::GpuKernelId::zdefocus_round_fast_f64, 0, &job, &slotRuns));
    for (uint32_t k = 0; k < job.params.count; ++k) {
        if (!job.marked[k] || (job.source[k] < 0)) {
            continue;
        }
        const Fixture& f = fixtures()[job.source[k]];
        const std::vector<BokehRun> want = f.kernel.quantised(BokehKernel::kTextureLevels).runs();
        const LensCellCentre centre = lensCellCentre(want, kCapX, kCapY);
        expectSameRuns(slotRuns[k].runs, want, f.name);
        EXPECT_LE(ulps(slotRuns[k].centreX, (float)centre.x), 1) << f.name << ": " << slotRuns[k].centreX << " vs " << centre.x;
        EXPECT_LE(ulps(slotRuns[k].centreY, (float)centre.y), 1) << f.name << ": " << slotRuns[k].centreY << " vs " << centre.y;
        expectSameBounds(slotRuns[k], centre, f.name);
        std::printf("%s: %zu taps, %zu runs\n", f.name.c_str(), f.kernel.weights().size(), want.size());
    }
#endif
}

// In float the device's Fast rounding may step a weight the other way from the CPU's, but keeps the
// CPU's rounded kernel within the centroid, spread and harmonic bounds tracedQuantised() holds.
TEST(TracedRoundGpu, SingleFastRoundingKeepsTheCpusShape)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    RoundJob job;
    std::vector<TracedGpu::SlotRuns> slotRuns;
    ASSERT_TRUE(roundAndRead(*runtime, gpu::GpuKernelId::zdefocus_round_fast, 0, &job, &slotRuns));
    for (uint32_t k = 0; k < job.params.count; ++k) {
        if (!job.marked[k] || (job.source[k] < 0)) {
            continue;
        }
        const Fixture& f = fixtures()[job.source[k]];
        const std::vector<BokehRun> want = f.kernel.quantised(BokehKernel::kTextureLevels).runs();
        const RunMoments ref = runMoments(want);
        const double about[2] = { ref.x, ref.y };
        const RunMoments got = runMoments(slotRuns[k].runs, about);
        const RunMoments refShape = runMoments(want, about);
        EXPECT_LE(std::hypot(got.x - ref.x, got.y - ref.y), 0.02 * std::hypot(ref.x, ref.y) + 0.02) << f.name;
        EXPECT_LE(std::abs(got.spread - ref.spread), 0.015 * ref.spread + 1e-12) << f.name;
        for (int m = 2; m <= 6; ++m) {
            EXPECT_LE(std::abs(got.h[m] - refShape.h[m]), 0.01 * refShape.reach[m] + 1e-12) << f.name << " harmonic " << m;
        }
        const LensCellCentre centre = lensCellCentre(slotRuns[k].runs, kCapX, kCapY);
        EXPECT_NEAR(slotRuns[k].centreX, centre.x, 1e-4) << f.name;
        EXPECT_NEAR(slotRuns[k].centreY, centre.y, 1e-4) << f.name;
        expectSameBounds(slotRuns[k], centre, f.name);
    }
#endif
}

// With the weights passed unrounded both variants give the exact kernel's runs bit for bit.
TEST(TracedRoundGpu, ExactWeightsPassThrough)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const bool f64 = hasFloat64(*runtime);
    for (bool useF64 : { false, true }) {
        if (useF64 && !f64) {
            continue;
        }
        RoundJob job;
        std::vector<TracedGpu::SlotRuns> slotRuns;
        ASSERT_TRUE(roundAndRead(*runtime, useF64 ? gpu::GpuKernelId::zdefocus_round_fast_f64 : gpu::GpuKernelId::zdefocus_round_fast, TracedGpu::kRoundExact, &job,
                                 &slotRuns));
        for (uint32_t k = 0; k < job.params.count; ++k) {
            if (!job.marked[k] || (job.source[k] < 0)) {
                continue;
            }
            const Fixture& f = fixtures()[job.source[k]];
            const std::string what = f.name + (useF64 ? " (double)" : " (float)");
            const std::vector<BokehRun> want = f.kernel.runs();
            const LensCellCentre centre = lensCellCentre(want, kCapX, kCapY);
            expectSameRuns(slotRuns[k].runs, want, what);
            if (useF64) {
                // Unrounded weights are summed in another order on the device, so a centre that cancels
                // to about 0 lands on double rounding noise near 1e-16, where float ulps mean nothing.
                const double floor = 1e-12;
                if (std::abs(centre.x) > floor) {
                    EXPECT_LE(ulps(slotRuns[k].centreX, (float)centre.x), 1) << what << ": " << slotRuns[k].centreX << " vs " << centre.x;
                } else {
                    EXPECT_NEAR(slotRuns[k].centreX, centre.x, floor) << what;
                }
                if (std::abs(centre.y) > floor) {
                    EXPECT_LE(ulps(slotRuns[k].centreY, (float)centre.y), 1) << what << ": " << slotRuns[k].centreY << " vs " << centre.y;
                } else {
                    EXPECT_NEAR(slotRuns[k].centreY, centre.y, floor) << what;
                }
            } else {
                EXPECT_NEAR(slotRuns[k].centreX, centre.x, 1e-4) << what;
                EXPECT_NEAR(slotRuns[k].centreY, centre.y, 1e-4) << what;
            }
            expectSameBounds(slotRuns[k], centre, what);
        }
    }
#endif
}

// In double the device's Accurate rounding picks tracedQuantised()'s candidate and gives its runs bit
// for bit: both normalise by the same exact sum. A choice could differ only where a moment lies
// within a few ulps of its bound, as the device sums the moments in a different order.
TEST(TracedRoundGpu, DoubleAccurateRoundingMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime) || !hasFloat64(*runtime)) {
        return;
    }
    RoundJob job;
    std::vector<TracedGpu::SlotRuns> slotRuns;
    ASSERT_TRUE(roundAndRead(*runtime, gpu::GpuKernelId::zdefocus_round_accurate_f64, TracedGpu::kRoundChoice, &job, &slotRuns));
    bool sawRejected = false;
    bool sawRounded = false;
    for (uint32_t k = 0; k < job.params.count; ++k) {
        if (!job.marked[k] || (job.source[k] < 0)) {
            continue;
        }
        const Fixture& f = fixtures()[job.source[k]];
        const BokehTracedChoice want = f.kernel.tracedChoice();
        if (f.name == "all rejected") {
            EXPECT_EQ(want.stepsPerOctave, 0) << "the fixture no longer rejects every candidate";
            sawRejected = true;
        }
        sawRounded = sawRounded || (want.stepsPerOctave != 0);
        const uint32_t choice = job.params.choiceOffset + 2u * k;
        EXPECT_EQ((int)job.words[choice], want.stepsPerOctave) << f.name;
        EXPECT_EQ((int)job.words[choice + 1], want.octaves) << f.name;
        const std::vector<BokehRun> runs = f.kernel.tracedQuantised().runs();
        const LensCellCentre centre = lensCellCentre(runs, kCapX, kCapY);
        expectSameRuns(slotRuns[k].runs, runs, f.name);
        EXPECT_LE(ulps(slotRuns[k].centreX, (float)centre.x), 1) << f.name << ": " << slotRuns[k].centreX << " vs " << centre.x;
        EXPECT_LE(ulps(slotRuns[k].centreY, (float)centre.y), 1) << f.name << ": " << slotRuns[k].centreY << " vs " << centre.y;
        expectSameBounds(slotRuns[k], centre, f.name);
        std::printf("%s: %d steps per octave, %d octaves, %zu runs\n", f.name.c_str(), want.stepsPerOctave, want.octaves, runs.size());
    }
    EXPECT_TRUE(sawRejected);
    EXPECT_TRUE(sawRounded);
#endif
}

// In float the device's Accurate rounding may pick another candidate, but what it keeps holds the
// exact kernel's centroid, spread and harmonics to tracedQuantised()'s bounds.
TEST(TracedRoundGpu, SingleAccurateRoundingKeepsTheBounds)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    RoundJob job;
    std::vector<TracedGpu::SlotRuns> slotRuns;
    ASSERT_TRUE(roundAndRead(*runtime, gpu::GpuKernelId::zdefocus_round_accurate, TracedGpu::kRoundChoice, &job, &slotRuns));
    for (uint32_t k = 0; k < job.params.count; ++k) {
        if (!job.marked[k] || (job.source[k] < 0)) {
            continue;
        }
        const Fixture& f = fixtures()[job.source[k]];
        const uint32_t choice = job.params.choiceOffset + 2u * k;
        if (job.words[choice] == 0u) {
            expectSameRuns(slotRuns[k].runs, f.kernel.runs(), f.name + " (unrounded)");
        } else {
            const RunMoments exact = runMoments(f.kernel.runs());
            const double about[2] = { exact.x, exact.y };
            const RunMoments got = runMoments(slotRuns[k].runs, about);
            const double slack = 1e-5;
            EXPECT_LE(std::hypot(got.x - exact.x, got.y - exact.y), (0.02 + slack) * std::hypot(exact.x, exact.y) + 0.02 + slack) << f.name;
            EXPECT_LE(std::abs(got.spread - exact.spread), (0.015 + slack) * exact.spread + slack) << f.name;
            for (int m = 2; m <= 6; ++m) {
                EXPECT_LE(std::abs(got.h[m] - exact.h[m]), (0.01 + slack) * exact.reach[m] + slack) << f.name << " harmonic " << m;
            }
        }
        const LensCellCentre centre = lensCellCentre(slotRuns[k].runs, kCapX, kCapY);
        EXPECT_NEAR(slotRuns[k].centreX, centre.x, 1e-4) << f.name;
        EXPECT_NEAR(slotRuns[k].centreY, centre.y, 1e-4) << f.name;
        expectSameBounds(slotRuns[k], centre, f.name);
        std::printf("%s: %u steps per octave, %u octaves, %zu runs\n", f.name.c_str(), job.words[choice], job.words[choice + 1], slotRuns[k].runs.size());
    }
#endif
}
