# Pixel aspect in RoI, RoD and cache keys

Audit and design note for M366 - Mixed Pixel Aspect Tiles (tasks M366.P1.T1 and M366.P1.T2). Line
references are to commit 6dfffbf604 (main, after M300 - Unified Tiered Cache). The milestone's own line
numbers predate M300; every site below was found again with `git grep`.

The user's framing (2026-11-07): pixel aspect is display metadata and a pixel is still a pixel, so
question the conversions before patching.

## Outcome

The user chose Option A (2026-12-16). Option B was declined. The model now in force:

- **Pixel aspect is applied once, where a consumer's RoI action answers, at its clip ratio.** The
  request pass converts each input's canonical RoI to level-0 pixels at the consumer's clip ratio
  `par(inputNb)` and plans the input for those pixels. The input's RoI action gets that window
  back in its own canonical coordinates, at its own ratio and clipped to its RoD; the plan itself
  and the identity check keep it unclipped. A window read at the input's
  own ratio is passed on unconverted, so a graph whose nodes share one ratio plans exactly the
  regions it did before.
- **Identity edges are read on the identity node's grid.** renderRoI hands an identity's input the
  pixels it was asked for, unchanged, so the request pass forwards the identity node's unclipped
  window to that input at the identity node's own ratio, and the input is planned for those pixels.
- **The plan is in pixels.** Each frame/view keeps one level-0 pixel RoI on the node's own grid
  (`FrameViewRequestFinalData::finalPixelRoI`), merged as a bounding box and enclosed at a task's
  mipmap level by `downscalePlannedPixelRoI` (behind `NodeFrameRequest::getFrameViewPixelRoI`). The scheduler, getImage, the render
  action's prefetch, the frame store, the deep path and the GPU source region all read it. An
  incremental pass reports its new work as level-0 pixel rectangles. There is no canonical final RoI.
  Each frame/view also keeps the canonical bounding box of the windows its own actions were asked
  about (`actionWindow`). A visit re-runs the node's RoI action unless both boxes already hold its
  window: two windows that differ only below a pixel enclose the same pixels but can need different
  input columns, and a same-ratio graph would otherwise plan an input narrower than before. Context
  node requests are asked for that canonical box. A getImage roto or mask input reads the planned
  pixel region like any other input.
- **The region a node reads is the region its input is rendered for.** getImage's `*roiPixel` and
  the input render share one region, so a tile no longer depends on what the cache holds. Outside a
  plan, a region converts once: the input's RoD at the input's own ratio, any other region at the
  consumer's clip ratio.
- **Pixel aspect is not in image keys.** ImageKey has no pixel aspect field (K1-K7). A ratio change
  reaches the node hash through its source, as before.
- **The GPU contract** (Engine/Nodes/Image/ResampleExecutor.h, `resampleGpuSourceRoI` and
  `recordResampleGpu`) reads the source at the source clip's pixel aspect ratio, for both the matrix
  form and the offset form with `kClipsSourceToRoI`.

`transformInputRois` (T1) now takes the input clip's ratio on the consumer side of a concatenated
matrix and the chain source's ratio on the other (M910 - Input RoI Pixel Aspect). The region it leaves
is in the source's own canonical coordinates, so the request pass, the render action's prefetch and
getImage read a source that a concatenation reroutes to at the source's own ratio, not at the
consumer's clip ratio (T2, P2, G1), and the consumer's own matrix starts from its clip's ratio because
the concatenated matrix already ends there (N1). The identity-split
RoD intersection (RR7) is correct as it stands. Rows the fix changed are marked **Done** in the audit
below; every other row describes code the fix left alone.

## Spaces

- **Canonical**: `x_c = x_p * par / scale`, `y_c = y_p / scale`. Region-of-definition and
  region-of-interest actions answer in canonical coordinates (the OpenFX contract).
- **Pixel space of a node**: the integer grid its images are stored in, at a mipmap level. An image's
  pixels are never resampled for pixel aspect anywhere in the engine. A node's output pixel `i` is
  produced in its own pixel space, at its output pixel aspect `par(-1)`.
- **Clip pixel aspect** `par(inputNb)`: what a node's input clip reports. For a node without
  `supportsMultipleClipPARs()` (the default; every native node except Reformat and AutoStraighten),
  `clampMetadata` forces it to the output pixel aspect (row M4). OpenFX says the host must then resample
  the input to that ratio (EffectInstance.h:3043); Natron does not, so such a node reads input pixel
  `i` as if it were its own pixel `i`. That is the "a pixel is a pixel" model, already in force for
  pixel data, but not for the regions that decide which pixels get rendered.

Mipmap level and proxy scale multiply in independently of pixel aspect (`x_p = x_c * scale / par`),
so they add no mismatch of their own. A conversion pair at the same `par` and different levels
(`toNewMipmapLevel`, `upscalePowerOfTwo`) cancels the pixel aspect except for enclosing rounding.
A pair at different pixel aspects does not cancel at any level, and at level `l` the enclosing
rounding happens at `2^l * par` canonical units, so a mismatch can also differ by one pixel from one
level to the next.

## Audit

"Removing it" means dropping the pixel aspect from the conversion (using 1). "Yes" means a region
moves whenever the pixel aspect is not 1, so pixels can change. "Round trip" means the same pixel
aspect is applied both ways and cancels. "Label" means the value is only stored on an image, which
later rows read.

### Cache keys

| # | Site | Pixel aspect | Maps | Purpose | Removing it changes pixels? |
| --- | --- | --- | --- | --- | --- |
| K1 | Engine/EffectInstance.cpp:1016 `outputCacheKey` | constant `1.` | key field | the one place renderRoI, probe and scheduler build an ImageKey | No. Every caller passes this; the field is always 1. **Done**: the key has no pixel aspect field; `outputCacheKey` passes none |
| K2 | Engine/ImageKey.cpp:60, :76-82, :185, :202; ImageKey.h:50 | stored `_pixelAspect` | key field | hashed and compared | No. Constant 1 everywhere (K1, K5, K6); dropping it only changes the hash layout. **Done**: the field, its hash append and its equality term are removed |
| K3 | Engine/Image.cpp:817 | `key._pixelAspect` | disk-tier entry bytes | serialises the key into a disk-tier entry | No. Dropping it changes the entry layout, which the build identity already re-keys. **Done**: the disk-tier entry no longer stores it |
| K4 | Engine/ImageSerialization.h:67; Engine/ViewIdxSerialization.h:61 | `_pixelAspect` | boost archive | legacy serialisation | No. **Done**: removed from both archives |
| K5 | Engine/EffectInstanceRenderDeep.cpp:691 | constant `1.` | key field | flattened deep layers' ImageKey | No. **Done**: no longer passed |
| K6 | Engine/GpuRegionTask.cpp:809-820 | constant `1.` in `layout.key` | key field | device image's key, so OfxClipInstance tells fetched images apart | No. **Done**: no longer passed |
| K7 | Engine/RenderScheduler.cpp:1647 | constant `1.` via K1 | key field | placement and store key for a task | No. **Done**: no longer passed |
| K8 | Engine/DeepImageKey.h:46-49 | none | — | DeepImageKey has no pixel aspect field | — |

At the audit, docs/cache-invalidation/image-caches.md recorded the key field as always `1.`, and
docs/cache-invalidation/gpu.md had the placement probe use that constant; both now say the key has no
pixel aspect. The key never needed the pixel aspect: a pixel aspect change reaches the node hash
through its source (a Read's knob through input hashes, the project format through the project
digest, keys.md:20 and :113).

### Cache fit and probe (M300)

| # | Site | Pixel aspect | Maps | Purpose | Removing it changes pixels? |
| --- | --- | --- | --- | --- | --- |
| C1 | Engine/EffectInstance.cpp:1033 `settledRestAt` | node's own (from caller) | canonical RoD → entry pixels | clips an upscaled region to the entry's RoD before reading its bitmap | Yes: coverage is measured over the wrong columns |
| C2 | Engine/EffectInstance.cpp:1151 `probeOutputInCache` | project format's | format pixels → canonical | drops entries whose project-format RoD is stale | Yes when the project pixel aspect is not 1: every such entry looks stale |
| C3 | Engine/EffectInstance.cpp:1182 | node's own, both ways | pixel (level) → canonical → pixel (0), clipped to RoD at 0 | the full-scale region a full-scale-then-downscale node probes | Round trip for the region; the RoD clip: Yes |
| C4 | Engine/EffectInstance.cpp:1217 | node's own | missing pixel rects → canonical | reports the uncovered part as a canonical RoI | Yes: it feeds the RoI action (RenderScheduler.cpp:936) |
| C5 | Engine/EffectInstance.cpp:1541 `lookupFrameStore` | input's own | input canonical RoD → input pixels | clips the frame-store request to the input's RoD | Yes |
| C6 | Engine/RenderScheduler.cpp:931 | node's own | C4's canonical → pixels | device part still missing | Round trip with C4 |

### getImage (Engine/EffectInstance.cpp `EffectInstance::getImage`)

| # | Site | Pixel aspect | Maps | Purpose | Removing it changes pixels? |
| --- | --- | --- | --- | --- | --- |
| G1 | :2269 | this node's clip, `par(inputNb)` (forced to output for a single-ratio node); the source's own when a concatenated transform redirects the fetch | — | the `par` the rest of getImage uses | — |
| G2 | :2282 | clip | consumer canonical RoI → pixels | `pixelRoI`, returned as `*roiPixel`: the region the caller is told it may read | Yes. **Disagrees with G4** when clip ≠ input's own. **Done**: in a planned render `pixelRoI` is the planned pixel RoI of the input, made at this clip's ratio; outside a plan the input's RoD converts at the input's own ratio and any other region at the clip's |
| G3 | :2292 | clip | — | roto stroke image during painting | Yes (roto) |
| G4 | :2391-2392 | input's own `par(-1)` | consumer canonical RoI → input pixels | `inputPixelRoI`: the region the input is rendered for and the frame store is asked for (added by M300) | Yes. **Disagrees with G2**. **Done**: `inputPixelRoI` is `pixelRoI`, so G2 and G4 agree |
| G5 | :2459, :2465 | clip | input canonical RoD → pixels, image labelled clip | zero plane for a colourless input, bounds `pixelRoI ∩ RoD` | Yes; mixes the input's RoD with the clip's grid |
| G6 | :2510-2512 | clip | input RoD → level-0 pixels, image labelled clip | upscale for a node without render scale | Yes; labels input pixels with the clip ratio |
| G7 | :2521 | clip | `pixelRoI` level → 0 | rescales the reported region | Round trip |

### Regions of definition

| # | Site | Pixel aspect | Maps | Purpose | Removing it changes pixels? |
| --- | --- | --- | --- | --- | --- |
| R1 | Engine/EffectInstance.cpp:2567-2568 `calcDefaultRegionOfDefinition` | node's own | output format pixels → canonical | default RoD | Yes: the RoD shrinks by 1/par |
| R2 | Engine/EffectInstance.cpp:2680-2682 `ifInfiniteApplyHeuristic` | node's own | format → canonical | bounds an infinite RoD | Yes |
| R3 | Engine/EffectInstance.cpp:3027 `getImageFromCacheAndConvertIfNeeded` | project format's | format → canonical | project-format RoD staleness, as C2 | Yes |
| R4 | Engine/EffectInstance.cpp:3080, :3088 | cached image's | RoD → coarser-level pixels | downscales a finer cached entry | Yes (bounds) |
| R5 | Engine/Image.cpp:1063, :1103 | image's | RoD → bounds | bounds when none are given; DEBUG bounds check | Yes / No (debug) |

### Transform concatenation

| # | Site | Pixel aspect | Maps | Purpose | Removing it changes pixels? |
| --- | --- | --- | --- | --- | --- |
| T1 | Engine/EffectInstance.cpp `transformInputRois` | input clip's to pixels, chain source's back | canonical ↔ pixel around a pixel-space matrix | moves an input RoI through a concatenated transform | Yes. **Done** (M910 - Input RoI Pixel Aspect): the matrix maps the source's pixels to the input clip's, which differ when a node of the chain changes the ratio or the consumer has several clip ratios; tested by PixelAspectMultiRatioTest |
| T2 | Engine/ParallelRenderArgs.cpp request pass | source's own for a rerouted input | T1's region → source pixels | calls T1, then plans the chain's source | Yes. **Done** (M910 - Input RoI Pixel Aspect): T1 reads the ratios from the metadata, so the request pass passes none; the source a concatenation reroutes to is planned at its own ratio, since T1 leaves its region in the source's canonical coordinates. At the consumer's clip ratio it was planned for the wrong columns whenever a node of the chain changed the ratio |

### Request pass and scheduler

| # | Site | Pixel aspect | Maps | Purpose | Removing it changes pixels? |
| --- | --- | --- | --- | --- | --- |
| P1 | Engine/ParallelRenderArgs.cpp:1144 | node's own | render window → pixels | identity region | Yes |
| P2 | Engine/ParallelRenderArgs.cpp:474, :500 | input's own | planned canonical RoI → input pixels | input pre-render region in the render action's prefetch | Yes; same choice as G4. **Done**: the planned pixel RoI; outside a plan the region converts at the consumer's clip ratio, or at the source's own for a rerouted input (M910 - Input RoI Pixel Aspect) |
| S1 | Engine/RenderScheduler.cpp:772-774 | node's own | merged canonical `finalRoi` → pixels | the pixel region a task renders: every consumer's canonical request, merged, then converted once at the producer's ratio | Yes. This is where a single-ratio consumer's request lands in the wrong columns. **Done**: the task renders the planned level-0 pixel RoI (`finalPixelRoI`), enclosed at its level; there is no canonical final RoI any more |
| S2 | Engine/RenderScheduler.cpp:790-792 | node's own | RoD → pixels | task RoD and size estimate | Yes |
| S3 | Engine/RenderScheduler.cpp:1548 | finer device image's | RoD → pixels | reuses a finer device image | Yes |
| S4 | Engine/GpuRegionTask.cpp:809 | node's own | — | `layout.par`, label of a device image | Label |
| S5 | Engine/GpuRegionTask.cpp:1017 | layout's | RoD → level-0 pixels | full-scale slot of a downscaling task | Yes |
| S6 | Engine/GpuRegionTask.cpp:1629 | imported image's | — | label | Label |

### renderRoI (Engine/EffectInstanceRenderRoI.cpp `EffectInstance::renderRoI`)

| # | Site | Pixel aspect | Maps | Purpose | Removing it changes pixels? |
| --- | --- | --- | --- | --- | --- |
| RR1 | :611 | node's own | — | the `par` renderRoI uses | — |
| RR2 | :767 | own | RoD → pixels | identity check region | Yes |
| RR3 | :927-928 | own | RoD → pixels at level and 0 | image bounds | Yes |
| RR4 | :934, :966 | own | level ↔ 0 | full-scale RoI | Round trip |
| RR5 | :976 | own | pixel RoI → canonical | canonical RoI of the render | Yes |
| RR6 | :1310 | own | paint stroke bbox → pixels | stroke clearing | Yes |
| RR7 | :1483 | own | intersection of the inputs' canonical RoDs → pixels | identity-split optimisation | Yes. Correct: the intersection is canonical and the split rectangles are in this node's pixels, so this node's ratio is the right one. Runs only during a paint stroke, which no node with several clip ratios takes part in |
| RR8 | :1581 | own | rect → canonical | render window handed to `renderInputImagesForRoI` and the RoI action | Yes |
| RR9 | :1658 (→ EffectInstance.cpp:3311-3347) | own | — | `allocateImageLayer` label; bounds are passed in | Label |
| RR10 | :1679-1684 | own; cached image's | RoD → pixels | downscale of a cached full-scale image | Yes |
| RR11 | :1818 (→ :2108, :2212) | own | — | `tiledArgs->par` | Label |
| RR12 | :1963, :2061 | own | RoD → pixels | DEBUG checks | No |
| RR13 | :383, :2014 | image's | — | converted image labels | Label |
| RR14 | :2039 | own | level → level | downscaled original RoI | Round trip |

### Tiled render and handlers (Engine/EffectInstance.cpp)

| # | Site | Pixel aspect | Maps | Purpose | Removing it changes pixels? |
| --- | --- | --- | --- | --- | --- |
| TR1 | :3546 | own | level → level | rect to render | Round trip |
| TR2 | :3613, :3627, :3640 | own; input image's | RoD → pixels | `#ifndef NDEBUG` bounds checks | No |
| TR3 | :3777, :3802 | input's; texture's | — | depth copy, GL read-back labels | Label |
| TR4 | :3982-3987 | render image's | RoD → pixels | identity-layer upscale | Yes |
| TR5 | :3970, :4046, :4060, :4279, :4311, :4320, :4427, :4449, :4459 | image's | — | temporary images | Label |
| TR6 | :5004-5007 `renderOverlayImages` | own | visible canonical → pixels | overlay image RoI | Yes |

### Deep (Engine/EffectInstanceRenderDeep.cpp)

| # | Site | Pixel aspect | Maps | Purpose | Removing it changes pixels? |
| --- | --- | --- | --- | --- | --- |
| D1 | :244, :263 | own | RoD → pixels | clips the deep RoI | Yes |
| D2 | :388 | own | bounds to render → canonical | window for the RoI action | Yes |
| D3 | :419 | input's own | input canonical RoI → input pixels | deep input render region | Yes. Same choice as G4, and the same bug for a single-ratio deep node: its op reads input samples at its own indices, the lookup (:136-160) serves a larger cached entry when one exists, and a fresh render covers only the input-ratio region. **Done**: at this node's clip ratio `par(i)` |
| D4 | :639, :747 | own | RoD → pixels | flattened bounds | Yes |
| D5 | :778 | own | — | flattened image label | Label |

### Clip pixel aspect metadata (forced and multiple)

| # | Site | Pixel aspect | Maps | Purpose | Removing it changes pixels? |
| --- | --- | --- | --- | --- | --- |
| M1 | Engine/EffectInstance.cpp:8315 | first input's | — | default ratio source | — |
| M2 | Engine/EffectInstance.cpp:8352-8383 `getDefaultMetadataFromInputs` | first input's, project's, or each input's (multiple) | — | sets every clip's ratio; a single-ratio node takes the first input's for all | metadata only |
| M3 | Engine/EffectInstance.cpp:8476-8477 `copyOutputMetadata` | — | — | copies the output ratio | metadata only |
| M4 | Engine/EffectInstance.cpp:9268-9278 `clampMetadata` | output's | — | **forced clip path**: a single-ratio node's every clip takes its output ratio, after the node's own metadata (so Crop with a Format extent at 2 reports clip 2 over a ratio-1 source) | metadata only, but it is what G2, the matrix Resample (N1) and N3 read |
| M5 | Engine/EffectInstance.cpp:9350-9387 `refreshStreamWarnings` | — | — | warns when a single-ratio node's input ratio differs | No (UI) |
| M6 | Engine/NodeInputs.cpp:1062 | input's | — | refuses inputs of differing ratios to a single-ratio node | No (connection rule) |
| M7 | Engine/Nodes/Transform/Reformat.h:210; AutoStraighten.h:262 | — | — | **multiple clip path**: clip ratio = input's own, so G2 and G4 agree | — |

### Node-side consumers of the clip ratio (Engine/Nodes/Image/ResampleExecutor.cpp)

| # | Site | Pixel aspect | Maps | Purpose | Removing it changes pixels? |
| --- | --- | --- | --- | --- | --- |
| N1 | :363, :716, :802 | clip `par(sourceInput)` and output | canonical matrix → source pixels → output pixels | matrix-form sampling, its RoI and the matrix handed for concatenation | Yes. Reads input pixels at clip-ratio positions, like G2. With a concatenated input matrix the CPU path builds this node's own matrix from the clip's ratio, not the fetched source image's, as the input matrix maps the source's pixels to the clip's (M910 - Input RoI Pixel Aspect) |
| N2 | :480, :535 | via G2 | — | CPU offset form: `readable = srcBounds ∩ srcRoI`, `srcRoI` = G2 | the clip that makes the bug visible |
| N3 | :927 | input's own | source RoD → pixels | GPU: valid part of the source buffer | Yes |
| N4 | :936 | clip | source canonical RoI → pixels | GPU offset form `clipSourceToRoI`, mirroring N2 | Yes; this is the GPU contract below |
| N5 | :883-893 `resampleGpuSourceRoI` | input's own | source canonical RoI → pixels | GPU source region (matrix form, and `getGpuInputRoI`) | Yes; mirrors G4. **Done**: at the source clip's ratio `par(sourceInput)`, the region the source is planned for |

Adjacent and outside the RoI/RoD/key scope, not counted: Engine/OfxClipInstance.cpp:1614 and :1630
give an OpenFX plug-in the image's own ratio for its RoD in pixels while the clip reports M4's;
ViewerInstance.cpp's conversions are display.

**Row count: 73.**

## The documented GPU contract

Engine/Nodes/Image/ResampleExecutor.h:238-243 (`recordResampleGpu`):

> Records request over args.outputRect of args.output through plan, as runResampleCpu() renders it.
> The source is clipped to its region of definition and, for the matrix form, to
> resampleGpuSourceRoI(); with clipSourceToRoI, the offset form clips it to that same region of
> interest enclosed at the source clip's pixel aspect ratio, the region getImage() reports.

And at the site, Engine/Nodes/Image/ResampleExecutor.cpp:931-933:

> runResampleCpu() clips to the region getImage() reports, which encloses the region of interest at
> the source clip's pixel aspect ratio. A node that does not take several clip ratios reports its
> own there, whatever the source renders in.

Its counterpart for the source region, Engine/Nodes/Image/ResampleExecutor.cpp:890-891:

> The source renders its region of interest in its own pixels, as the CPU's request pass asks it to,
> even when this node's source clip reports another pixel aspect ratio.

Engine/Nodes/Image/Op.h:479-480 and Engine/Nodes/README.md:1241-1243 state the CPU side: an offset op
with `kClipsSourceToRoI` reads "the source as zero outside the region of interest it was fetched
for". Crop is the one op that sets it (Engine/Nodes/Transform/Crop.h:88). Tests that pin the
contract: Tests/Native/NativeCropGpu_Test.cpp:240-266 (`InputRegionIsTheNodesRegionOfInterest`, at
ratios 1 and 2) and the case "format reformat soft anamorphic" (:124), rendered through
`renderNodePlanesDirect`, which bypasses the caches (:285-287).

So the contract wrote the empty-cache CPU result into the GPU path: the GPU source was the input
task's buffer (rendered for S1's region, input ratio), clipped at the clip ratio. The quotes above are
the text at the audit; the contract now reads the source at the source clip's pixel aspect ratio (see
Outcome).

## Why the tile depends on the cache

Crop, a single-ratio node, with a Format extent at pixel aspect 2 over a ratio-1 source, its crop
rectangle at canonical x in [X1, X2]:

1. M4 sets Crop's source clip ratio to 2. Crop's offset and matte work in its own pixels
   (Engine/Nodes/Transform/Crop.cpp:155-157, :175-190), so output column `p` reads source column `p - offset`: it reads source
   columns about [X1/2, X2/2], as a single-ratio node must, since nothing resamples.
2. The request pass merges Crop's canonical RoI into the source's request; the scheduler converts it
   at the source's own ratio 1 (S1, RenderScheduler.cpp:774), and getImage renders or looks up the
   source for `inputPixelRoI` at ratio 1 (G4, EffectInstance.cpp:2391-2392): columns about [X1, X2].
3. getImage reports `pixelRoI` at the clip ratio 2 (G2, EffectInstance.cpp:2282) as `*roiPixel`.
   `runResampleCpu` sets `readable = srcBounds ∩ srcRoI` (ResampleExecutor.cpp:535) and reads zero
   (or the edge mode) outside it.
4. `srcBounds` is the bounds of whatever image `renderRoI` returned for G4's region. With an empty
   cache that is the fresh render, about [X1, X2] ∩ RoD, so columns [X1/2, X1) of [X1/2, X2/2] are
   outside `bounds ∩ RoI` and read black. When the cache holds a larger entry of the source (an
   earlier full-frame or viewer render), renderRoI returns that entry (EffectInstance.cpp
   `getImageFromCacheAndConvertIfNeeded` and the entry lookup in EffectInstanceRenderRoI.cpp), its
   bounds cover [X1/2, X1), and the same tile reads real pixels.

The result depends on the cache because the region the source is rendered for (G4, S1: input ratio)
and the region Crop reads (G2, N2: clip ratio) are two conversions of one canonical RoI at different
pixel aspects. Only the cache can fill the difference. The GPU path does the same at N5 and N4, so it
matches the cold CPU. The matrix-form Resample (N1) has the same split: it samples at clip-ratio
positions from a source rendered at the input ratio, without clipping, so it too reads only what the
render or the cache happened to cover. The deep path (D3) has the same split.

Before M300, G4 did not exist: getImage rendered the source for G2's region, so the single tile was
right, but the source's cached entry then grew past the region the request pass planned (the comment
at EffectInstance.cpp:2387-2390), which moved the dependence elsewhere instead of removing it.

## Proposal

Both options give the same pixels: a single-ratio consumer's request becomes source pixels at the
consumer's clip ratio, exactly once, which is what "a pixel is a pixel" means for regions. They
differ in where that happens.

### Option A: pixel-space RoI, no pixel aspect past the action boundary (chosen)

Convert each input's canonical RoI to pixels once, where the consumer's RoI action answers, at the
consumer's clip ratio, and carry pixel RoIs (with their mipmap level) through the request pass, the
scheduler, getImage, the frame store, deep and the GPU. Pixel aspect then only appears where a node's
own action converts its own canonical values (R1, R2, RR5, D2) and in display and transforms. Drop
the pixel aspect field from ImageKey.

- Files: Engine/ParallelRenderArgs.cpp and FrameViewRequest (merge in pixels; `finalRoi` becomes a
  pixel rect per level), Engine/RenderScheduler.cpp, Engine/EffectInstance.cpp (getImage,
  lookupFrameStore, continuations, probe), Engine/EffectInstanceRenderRoI.cpp,
  Engine/EffectInstanceRenderDeep.cpp, Engine/Nodes/Image/ResampleExecutor.cpp/.h,
  Engine/GpuRegionTask.cpp, Engine/ImageKey.cpp/.h, Engine/Image.cpp, docs. Well over five files, so
  P2.T2 would split per subsystem.
- GPU contract: N4's text stays (clip ratio), N5 changes from "in its own pixels" to "at the source
  clip's pixel aspect ratio"; `getGpuInputRoI` already works in pixels.
- Tests and goldens: anamorphic Crop, Position and lens cases (NativeCropGpu_Test "format reformat
  soft anamorphic", NativePositionGpu_Test, NativeLensDistortion*, LensModels*), the M64 PAR 2 strip
  cases, and any golden with a single-ratio node over a different source ratio. Requests mixing
  mipmap levels and full-scale-then-downscale nodes change shape.
- Risks: large; the request pass merges requests from consumers at different scales, which canonical
  made trivial; transform concatenation (T1) and identity splits (RR7) expect canonical; a regression
  in RoI planning shows up as missing tiles everywhere, not only at ratio 2.

### Option B: rescale at the one boundary, keep today's model (declined)

In `getRegionsOfInterest_public` (Engine/EffectInstance.cpp:5991-6009), for a node without
`supportsMultipleClipPARs()`, scale each input's canonical RoI in x by `inputPar / clipPar`, so the
canonical RoI is in the input's own canonical space. Then every later conversion at the input's own
ratio (S1, G4, P2, C5, D3, N5) lands on the columns the consumer reads. getImage's G2 switches to the
input's own ratio, so `*roiPixel` equals the rendered region, and N4 does the same. Optionally drop
the pixel aspect field from ImageKey (K1-K7), which changes no pixel.

- Files: Engine/EffectInstance.cpp, Engine/Nodes/Image/ResampleExecutor.cpp and .h, docs
  (this note, docs/cache-invalidation/image-caches.md, gpu.md). With the key cleanup add
  Engine/ImageKey.cpp/.h and Engine/Image.cpp.
- GPU contract: N4 changes from "enclosed at the source clip's pixel aspect ratio" to "enclosed at
  the source's own pixel aspect ratio, which after the clip rescale is the region the source
  renders"; N5's text holds as is.
- Tests and goldens: the same mixed-ratio cases as A change from a black strip to filled pixels; same
  ratio graphs (ratio 1 included) are untouched since the rescale factor is 1. NativeCropGpu_Test's
  RoI test should keep passing (it reads the rescaled RoI back); CacheEquivalence_Test warm and cold
  should agree on mixed-ratio graphs, which P2.T1's new test pins.
- Risks: a node that answers getRegionsOfInterest already in its input's canonical space (none found
  among single-ratio nodes) would be scaled twice; T1 still uses one ratio on both sides of the
  matrix, which is right for single-ratio nodes and stays suspect for Reformat-like nodes with several
  clip ratios (separate issue).

### Recommendation

Declined: the user chose Option A (see Outcome). The recommendation as made was Option B. It applies the user's model to regions (the consumer's view of pixels decides what an input
renders), changes three code files plus docs, leaves every ratio-1 graph bit-identical, and fixes the
CPU, GPU and deep paths together because they all draw their RoIs from `getRegionsOfInterest_public`.
Option A reaches the same pixels with a rewrite of the request pass and a much larger regression
surface; it is worth it only if pixel-space planning is wanted for its own sake.
