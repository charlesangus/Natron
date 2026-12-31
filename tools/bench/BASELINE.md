# Baseline 2026-09-25 at b0e212d5a

Machine: 4-core Intel N100, 15 GB RAM; release build running in the `natron-dev` container.

Run-to-run noise is up to 2x, so compare ratios between rows, not absolute values.

Commands run from the repo root. The stack samples in `build/bench/samples-*.txt` came from `tools/bench/profile_run.sh` on chain:1000 tiny, comp:300 tiny and chain:30 hd; the sample count and interval were not recorded. Records with `named` absent (the tiny chain rows) predate that field, so whether node names were explicit is not recorded for them.

Commands:

```
tools/bench/run_matrix.sh tiny tiny 5 0 chain:0,10,30,100,300,1000,3000 wide:10,30,100,300,1000,3000 comp:10,30,100,300
tools/bench/run_matrix.sh hd hd 3 0 chain:0,10,30,100,300 mixed:10,30,100,300 wide:10,30,100,300 comp:10,30,100,300
tools/bench/run_matrix.sh hdrange hd 1 8 chain:100 comp:100 wide:100
```

Frames per record: `frames` is the length of `frame_wall_s`; `range` is `range_frames`. Fields recorded per record: topo, n, nodes, res, named, build_s, warm_wall_s, warm_cpu_s, frame_wall_s, frame_wall_med_s, frame_cpu_s, parallelism, range_frames, range_wall_s, range_cpu_s, rss_before_mb, rss_peak_mb, counts.

## results-tiny.jsonl

| topo | n | res | named | frames | range frames | build (s) | median frame (s) | parallelism | range wall (s) | RSS before render (MB) |
|---|---|---|---|---|---|---|---|---|---|---|
| chain | 0 | tiny | absent | 5 | 0 | 0.03 | 0.0017 | 1.12 |  | 109 |
| chain | 10 | tiny | absent | 5 | 0 | 0.04 | 0.007 | 0.93 |  | 116 |
| chain | 30 | tiny | absent | 5 | 0 | 0.20 | 0.0168 | 1.00 |  | 128 |
| chain | 100 | tiny | absent | 5 | 0 | 0.72 | 0.0558 | 0.97 |  | 171 |
| chain | 300 | tiny | absent | 5 | 0 | 3.59 | 0.2673 | 0.96 |  | 295 |
| chain | 1000 | tiny | absent | 5 | 0 | 41.01 | 1.67 | 0.99 |  | 727 |
| chain | 3000 | tiny | absent | 5 | 0 | 914.37 | 16.42 | 0.99 |  | 1962 |
| wide | 10 | tiny | True | 5 | 0 | 0.06 | 0.0094 | 0.99 |  | 118 |
| wide | 30 | tiny | True | 5 | 0 | 0.18 | 0.0216 | 1.01 |  | 139 |
| wide | 100 | tiny | True | 5 | 0 | 0.83 | 0.0957 | 0.97 |  | 207 |
| wide | 300 | tiny | True | 5 | 0 | 2.35 | 0.3114 | 0.97 |  | 408 |
| wide | 1000 | tiny | True | 5 | 0 | 13.02 | 0.9599 | 0.98 |  | 1107 |
| wide | 3000 | tiny | True | 5 | 0 | 68.53 | 3.386 | 1.00 |  | 3106 |
| comp | 10 | tiny | True | 5 | 0 | 0.08 | 0.0131 | 0.95 |  | 123 |
| comp | 30 | tiny | True | 5 | 0 | 0.20 | 0.0288 | 0.98 |  | 139 |
| comp | 100 | tiny | True | 5 | 0 | 0.76 | 0.1205 | 1.02 |  | 193 |
| comp | 300 | tiny | True | 5 | 0 | 3.57 | 1.267 | 1.16 |  | 357 |

## results-hd.jsonl

| topo | n | res | named | frames | range frames | build (s) | median frame (s) | parallelism | range wall (s) | RSS before render (MB) |
|---|---|---|---|---|---|---|---|---|---|---|
| chain | 0 | hd | True | 3 | 0 | 0.01 | 0.1751 | 1.35 |  | 109 |
| chain | 10 | hd | True | 3 | 0 | 0.04 | 1.448 | 1.41 |  | 115 |
| chain | 30 | hd | True | 3 | 0 | 0.19 | 3.814 | 1.40 |  | 128 |
| chain | 100 | hd | True | 3 | 0 | 0.77 | 19.61 | 1.03 |  | 171 |
| chain | 300 | hd | True | 3 | 0 | 4.51 | 33.94 | 1.50 |  | 294 |
| mixed | 10 | hd | True | 3 | 0 | 0.07 | 2.274 | 1.60 |  | 120 |
| mixed | 30 | hd | True | 3 | 0 | 0.22 | 6.279 | 1.72 |  | 135 |
| mixed | 100 | hd | True | 3 | 0 | 0.95 | 23.88 | 1.66 |  | 188 |
| mixed | 300 | hd | True | 3 | 0 | 4.03 | 94.58 | 1.76 |  | 338 |
| wide | 10 | hd | True | 3 | 0 | 0.05 | 0.744 | 1.27 |  | 117 |
| wide | 30 | hd | True | 3 | 0 | 0.20 | 2.118 | 1.52 |  | 138 |
| wide | 100 | hd | True | 3 | 0 | 0.79 | 6.473 | 1.58 |  | 208 |
| wide | 300 | hd | True | 3 | 0 | 3.01 | 20.81 | 1.59 |  | 408 |
| comp | 10 | hd | True | 3 | 0 | 0.08 | 1.573 | 1.68 |  | 122 |
| comp | 30 | hd | True | 3 | 0 | 0.17 | 3.379 | 1.61 |  | 139 |
| comp | 100 | hd | True | 3 | 0 | 0.82 | 11.71 | 1.74 |  | 193 |
| comp | 300 | hd | True | 3 | 0 | 3.67 | 39.24 | 1.70 |  | 357 |

## results-hdrange.jsonl

| topo | n | res | named | frames | range frames | build (s) | median frame (s) | parallelism | range wall (s) | RSS before render (MB) |
|---|---|---|---|---|---|---|---|---|---|---|
| chain | 100 | hd | True | 1 | 8 | 0.58 | 9.269 | 1.73 | 66.7 | 171 |
| comp | 100 | hd | True | 1 | 8 | 0.78 | 11.34 | 1.78 | 74.3 | 193 |
| wide | 100 | hd | True | 1 | 8 | 0.69 | 5.399 | 1.77 | 36.5 | 208 |

## Baseline at M62 start (2026-10-03, ab2b06c90)

Machine: 4-core Intel N100, 15 GB RAM; `build/release` at `ab2b06c90` running in the `natron-dev` container. Run-to-run noise is up to 2x, so compare ratios between rows. `run_matrix.sh` now forwards `BENCH_NAMED` (default 1) to the container.

Commands run from the repo root:

```
tools/bench/run_matrix.sh m62base-tiny tiny 5 0 chain:100,1000 wide:1000 comp:300
BENCH_NAMED=0 BENCH_TIMEOUT=3600 tools/bench/run_matrix.sh m62base-tiny-unnamed tiny 5 0 chain:100,1000
tools/bench/run_matrix.sh m62base-hd hd 3 0 chain:30
tools/bench/profile_run.sh m62base-chain1000 60 0.5 BENCH_TOPO=chain BENCH_N=1000 BENCH_FRAMES=40 BENCH_RES=tiny
tools/bench/profile_run.sh m62base-hdchain30 60 0.5 BENCH_TOPO=chain BENCH_N=30 BENCH_FRAMES=20 BENCH_RES=hd
python3 tools/bench/analyze_stacks.py build/bench/samples-m62base-chain1000.txt
python3 tools/bench/analyze_stacks.py build/bench/samples-m62base-hdchain30.txt
python3 tools/bench/compare.py build/bench/results-tiny.jsonl build/bench/results-m62base-tiny.jsonl
python3 tools/bench/compare.py build/bench/results-hd.jsonl build/bench/results-m62base-hd.jsonl
```

Results are in `build/bench/results-m62base-tiny.jsonl`, `results-m62base-tiny-unnamed.jsonl` and `results-m62base-hd.jsonl`.

| topo | n | res | named | build (s) | median frame (s) | parallelism | RSS before render (MB) |
|---|---|---|---|---|---|---|---|
| chain | 100 | tiny | True | 0.40 | 0.0332 | 1.0 | 173 |
| chain | 1000 | tiny | True | 16.77 | 0.7266 | 1.0 | 731 |
| chain | 100 | tiny | False | 0.44 | 0.0344 | 1.0 | 173 |
| chain | 1000 | tiny | False | 23.07 | 0.7253 | 1.0 | 731 |
| wide | 1000 | tiny | True | 7.12 | 0.6223 | 1.0 | 1111 |
| comp | 300 | tiny | True | 2.11 | 0.8374 | 1.42 | 359 |
| chain | 30 | hd | True | 0.095 | 1.752 | 2.38 | 130 |

### Against the 2026-09-25 baseline

`compare.py` output (matching records only; the "only in before" notes are trimmed):

```
comp n=300 res=tiny named=True     build_s 3.568->2.105 x0.59  frame_s 1.267->0.8374 x0.66  parallelism 1.16->1.42 x1.22  rss_mb 357->359 x1.01
wide n=1000 res=tiny named=True    build_s 13.02->7.119 x0.55  frame_s 0.9599->0.6223 x0.65  parallelism 0.98->1 x1.02  rss_mb 1107->1111 x1.00
chain n=30 res=hd named=True       build_s 0.1873->0.095 x0.51  frame_s 3.814->1.752 x0.46  parallelism 1.4->2.38 x1.70  rss_mb 128->130 x1.02
```

The September tiny chain rows have `named` absent, so `compare.py` finds no match for the new chain records (`named` True or False). Compared by hand against the September rows (build_s, median frame_s):

| chain tiny n | September | M62 start, unnamed | build ratio | frame ratio |
|---|---|---|---|---|
| 100 | 0.72 s, 0.0558 s | 0.436 s, 0.0344 s | x0.61 | x0.62 |
| 1000 | 41.01 s, 1.67 s | 23.07 s, 0.7253 s | x0.56 | x0.43 |

Every configuration measured is faster than September; none is slower. Median frame time ratios: chain:100 tiny x0.62, chain:1000 tiny x0.43, wide:1000 tiny x0.65, comp:300 tiny x0.66, chain:30 hd x0.46. Build time ratios: x0.51 to x0.61. RSS is unchanged (x1.00 to x1.02). Chain:1000 tiny with explicit names builds in 16.8 s against 23.1 s with default names. chain:30 hd parallelism went from 1.40 to 2.38.

### Profiles

Stack samples: `build/bench/samples-m62base-chain1000.txt` (60 samples, 0.5 s interval, chain:1000 tiny, 40 frames) and `build/bench/samples-m62base-hdchain30.txt` (chain:30 hd, 20 frames). Percentages are of busy thread-samples, which were few (50 and 109) because eu-stack stops the process while it walks stacks; chain:1000 had 0.94 busy threads per sample and chain:30 hd had 1.88.

Top 10 self-time functions, chain:1000 tiny (50 busy thread-samples):

| % | function |
|---|---|
| 10.0 | `unlink_chunk.constprop.0` (libc) |
| 8.0 | `__dynamic_cast` (libstdc++) |
| 8.0 | `__strcmp_avx2` (libc) |
| 8.0 | `std::_Sp_counted_base<` (NatronRenderer) |
| 6.0 | `Natron::Node::getEffectInstance` |
| 6.0 | `Natron::NodeMetadata::getIsFrameVarying` |
| 4.0 | `Natron::KnobHolder::getHasAnimation` |
| 4.0 | `void` (Misc.ofx) |
| 4.0 | `Natron::applyNodeRedirectionsUpstream` |
| 4.0 | `__memcmp_avx2_movbe` (libc) |

Top inclusive functions, chain:1000 tiny: `Natron::isFrameVaryingOrAnimated_impl` 56%, `Natron::EffectInstance::treeRecurseFunctor` 54%, `Natron::EffectInstance::getInput` 46%, `Natron::EffectInstance::renderRoI` 42%, `Natron::EffectInstance::renderInputImagesForRoI` 42%, `Natron::Node::getInput` 40%, `Natron::Node::getInputInternal` 40%, `Natron::EffectInstance::renderRoIInternal` 32%, `Natron::applyNodeRedirectionsUpstream` 30%, `OFX::Host::ImageEffect::Instance::renderAction` 28%. Activity: engine:other 52%, plugin:render 26%, engine:identity 10%, engine:metadata 6%.

Top 10 self-time functions, chain:30 hd (109 busy thread-samples):

| % | function |
|---|---|
| 21.1 | (unnamed frame) (Misc.ofx) |
| 17.4 | `void` (Misc.ofx) |
| 11.0 | `void OFX::ofxsMaskMixPix<float, 4, 1, true>` (Misc.ofx) |
| 10.1 | `void Natron::Image::copyUnProcessedChannelsForComponents<float, 1, 4, 4>` |
| 6.4 | `Natron::Image::pixelAt` |
| 6.4 | `deflate_compress_greedy` (libdeflate) |
| 4.6 | `Natron::Image::checkForNaNsAndFix` |
| 4.6 | `__memcpy_avx_unaligned_erms` (libc) |
| 4.6 | `std::__fill_a1<unsigned char>` (libOpenImageIO) |
| 3.7 | `void OFX::ofxsPremult<float, 4, 1>` (Misc.ofx) |

Activity, chain:30 hd: plugin:other 58.7%, engine:image alloc/fill 21.1%, engine:other 11.0%, plugin:render 7.3%. 25 thread-samples were blocked, 24 of them in `Natron::OfxHost::multiThread`.

## After M62 (2026-10-04, 07349f257)

Machine: 4-core Intel N100, 15 GB RAM; `build/release` at `07349f257` running in the `natron-dev` container, one configuration at a time. Run-to-run noise is up to 2x, so compare ratios between rows. The "before" for every ratio is the M62-start baseline above (`results-m62base-*.jsonl`); rows without an m62base counterpart are compared by hand against the September `results-tiny.jsonl` / `results-hd.jsonl`.

Commands run from the repo root (`BENCH_TIMEOUT=3600` throughout):

```
tools/bench/run_matrix.sh m62after-tiny tiny 5 0 chain:100,1000,3000 wide:1000,3000 comp:300,1000
BENCH_NAMED=0 tools/bench/run_matrix.sh m62after-tiny-unnamed tiny 5 0 chain:100,1000
tools/bench/run_matrix.sh m62after-hd hd 3 0 chain:30,100 mixed:100 wide:100 comp:100
tools/bench/profile_run.sh m62after-chain1000 60 0.5 BENCH_TOPO=chain BENCH_N=1000 BENCH_FRAMES=40 BENCH_RES=tiny
tools/bench/profile_run.sh m62after-comp300 60 0.5 BENCH_TOPO=comp BENCH_N=300 BENCH_FRAMES=40 BENCH_RES=tiny
tools/bench/profile_run.sh m62after-hdchain30 60 0.5 BENCH_TOPO=chain BENCH_N=30 BENCH_FRAMES=20 BENCH_RES=hd
python3 tools/bench/analyze_stacks.py build/bench/samples-m62after-<name>.txt --top 15
tools/bench/sample_states.sh <pid> 600 0.1     # on a live chain:30 hd, 20 frames run; output in build/bench/states-hdchain30.txt
python3 tools/bench/compare.py build/bench/results-m62base-<tiny|tiny-unnamed|hd>.jsonl build/bench/results-m62after-<...>.jsonl
```

Results are in `build/bench/results-m62after-tiny.jsonl`, `results-m62after-tiny-unnamed.jsonl` and `results-m62after-hd.jsonl`. All 14 configurations exited 0; the whole matrix, profiles and states run took about 8 minutes.

| topo | n | res | named | build (s) | median frame (s) | parallelism | RSS before render (MB) |
|---|---|---|---|---|---|---|---|
| chain | 100 | tiny | True | 0.34 | 0.0306 | 1.0 | 173 |
| chain | 1000 | tiny | True | 6.55 | 0.3203 | 1.0 | 730 |
| chain | 3000 | tiny | True | 47.01 | 1.1225 | 1.0 | 1967 |
| wide | 1000 | tiny | True | 7.05 | 0.6497 | 1.0 | 1110 |
| wide | 3000 | tiny | True | 41.52 | 2.0576 | 1.0 | 3111 |
| comp | 300 | tiny | True | 1.32 | 0.2676 | 1.28 | 359 |
| comp | 1000 | tiny | True | 6.81 | 3.4466 | 2.09 | 921 |
| chain | 100 | tiny | False | 0.31 | 0.0301 | 1.0 | 173 |
| chain | 1000 | tiny | False | 6.93 | 0.3159 | 1.0 | 730 |
| chain | 30 | hd | True | 0.09 | 1.2958 | 2.61 | 130 |
| chain | 100 | hd | True | 0.31 | 5.3744 | 2.67 | 173 |
| mixed | 100 | hd | True | 0.36 | 12.2405 | 2.54 | 190 |
| wide | 100 | hd | True | 0.44 | 3.2296 | 2.55 | 209 |
| comp | 100 | hd | True | 0.38 | 6.6549 | 2.58 | 195 |

### Against the M62-start baseline

`compare.py` output (matching records; "only in after" notes trimmed to the rows handled by hand below):

```
tiny:
chain n=100 res=tiny named=True    build_s 0.4031->0.3426 x0.85  frame_s 0.0332->0.0306 x0.92  parallelism 1->1 x1.00  rss_mb 173->173 x1.00
chain n=1000 res=tiny named=True   build_s 16.77->6.551 x0.39  frame_s 0.7266->0.3203 x0.44  parallelism 1->1 x1.00  rss_mb 731->730 x1.00
comp n=300 res=tiny named=True     build_s 2.105->1.318 x0.63  frame_s 0.8374->0.2676 x0.32  parallelism 1.42->1.28 x0.90  rss_mb 359->359 x1.00
wide n=1000 res=tiny named=True    build_s 7.119->7.05 x0.99  frame_s 0.6223->0.6497 x1.04  parallelism 1->1 x1.00  rss_mb 1111->1110 x1.00

tiny-unnamed:
chain n=100 res=tiny named=False   build_s 0.4361->0.3059 x0.70  frame_s 0.0344->0.0301 x0.88  parallelism 1->1 x1.00  rss_mb 173->173 x1.00
chain n=1000 res=tiny named=False  build_s 23.07->6.932 x0.30  frame_s 0.7253->0.3159 x0.44  parallelism 1->1 x1.00  rss_mb 731->730 x1.00

hd:
chain n=30 res=hd named=True       build_s 0.095->0.0903 x0.95  frame_s 1.752->1.296 x0.74  parallelism 2.38->2.61 x1.10  rss_mb 130->130 x1.00
```

No row is flagged at the 1.5 threshold. Rows with no m62base record, compared by hand against September (build s, median frame s):

| config | September | After M62 | build ratio | frame ratio |
|---|---|---|---|---|
| chain 3000 tiny | 914.37, 16.42 | 47.01, 1.1225 | x0.051 | x0.068 |
| wide 3000 tiny | 68.53, 3.386 | 41.52, 2.0576 | x0.61 | x0.61 |
| comp 1000 tiny | never finished building | 6.81, 3.4466 | | |
| chain 100 hd | 0.77, 19.61 | 0.31, 5.3744 | x0.40 | x0.27 |
| mixed 100 hd | 0.95, 23.88 | 0.36, 12.2405 | x0.38 | x0.51 |
| wide 100 hd | 0.79, 6.473 | 0.44, 3.2296 | x0.55 | x0.50 |
| comp 100 hd | 0.82, 11.71 | 0.38, 6.6549 | x0.46 | x0.57 |

Chain tiny frame time per node: 0.306 ms (n=100), 0.320 ms (n=1000), 0.374 ms (n=3000). wide:1000 tiny did not change against m62base (build x0.99, frame x1.04).

### Profiles

Stack samples: `build/bench/samples-m62after-chain1000.txt`, `samples-m62after-comp300.txt`, `samples-m62after-hdchain30.txt`. The runs finished before the 60 samples were taken (render is much faster now), so the sample counts are 22, 16 and 47 and the busy thread-sample counts are 15, 19 and 114. The chain:1000 and comp:300 percentages rest on 15 and 19 thread-samples and are low confidence. Mean busy threads per sample: 0.68, 1.19, 2.43 (eu-stack stops the process while walking, so these understate concurrency).

chain:1000 tiny, top 10 self time (15 busy thread-samples; activity: plugin:render 46.7%, engine:other 26.7%, libc alloc/copy 13.3%, plugin:beginEnd 6.7%, engine:components 6.7%):

| % | function |
|---|---|
| 20.0 | `_int_malloc` (libc) |
| 13.3 | `unlink_chunk.constprop.0` (libc) |
| 6.7 | `Natron::OfxBooleanInstance::get` |
| 6.7 | `OFX::Image::getPixelAddress` (Misc.ofx) |
| 6.7 | `OFX::PropertySet::propGetString` (Misc.ofx) |
| 6.7 | `Natron::KnobHelper::getAllExpressionDependenciesRecursive` |
| 6.7 | `Natron::Node::setNodeIsRenderingInternal` |
| 6.7 | `void` (Misc.ofx) |
| 6.7 | `free` (libc) |
| 6.7 | `OFX::Host::Property::PropertyTemplate<IntValue>::getValue` |

Top inclusive, chain:1000: `renderRoI`, `treeRecurseFunctor`, `renderInputImagesForRoI` 86.7%; `renderRoIInternal` 66.7%; `OfxEffectInstance::render`, `renderHandler`, `OFX::Host::ImageEffect::Instance::mainEntry`, `renderAction`, `tiledRenderingFunctor`, `render_public` 53.3%; `_int_malloc` 33.3%; `operator new` 26.7%; `OFX::Host::Property::Set::Set` / `createProperty` 20.0%. `isFrameVaryingOrAnimated_impl`, `getInput`, `applyNodeRedirectionsUpstream` (56%, 46%, 30% at m62base) no longer appear. `copyTLSFromSpawnerThreadInternal` and `cleanupTLSForThread`: 0 samples in any of the three files.

comp:300 tiny, top 10 self time (19 busy thread-samples; activity: plugin:other 47.4%, plugin:render 36.8%, engine:other 10.5%, engine:image alloc/fill 5.3%; 5 blocked samples, all in `OfxHost::multiThread`):

| % | function |
|---|---|
| 26.3 | (unnamed frame) (Misc.ofx) |
| 10.5 | `ofxsMaskMixPix<float, 4, 1, true>` (Misc.ofx) |
| 10.5 | `CImg<float>::_cimg_recursive_apply` (CImg.ofx) |
| 5.3 | `double` (Misc.ofx) |
| 5.3 | `Image::checkForNaNsAndFix` |
| 5.3 | `_Sp_counted_ptr_inplace<std::map<int, std::map<ViewIdx, vector<OfxRangeD>>>>` |
| 5.3 | `OFX::Host::Property::Set::fetchProperty` |
| 5.3 | `QObject::thread` |
| 5.3 | `PixelCopierPremultMaskMix<float,4,1,float,4,1>::multiThreadProcessImages` (CImg.ofx) |
| 5.3 | `EffectInstance::aborted` |

Top inclusive, comp:300: `OFX::ImageProcessor::multiThreadFunction` 57.9%, `QThreadPoolThread::run` 52.6%, `renderInputImagesForRoI`/`renderRoI`/`treeRecurseFunctor` 47.4%, `renderHandler`/`renderRoIInternal`/`tiledRenderingFunctor` 42.1%, `OfxEffectInstance::render` 36.8%, `DefaultRenderFrameRunnable::renderFrame` 31.6%.

chain:30 hd, top 10 self time (114 busy thread-samples; activity: plugin:other 80.7%, engine:image alloc/fill 12.3%, engine:other 4.4%, plugin:render 2.6%; 36 blocked samples: 27 in `OfxHost::multiThread`, 6 in `Natron::` (unnamed), 3 in `OpenEXROutput::write_scanlines`):

| % | function |
|---|---|
| 36.8 | (unnamed frame) (Misc.ofx) |
| 23.7 | `void` (Misc.ofx) |
| 8.8 | `ofxsPremult<float, 4, 1>` (Misc.ofx) |
| 7.9 | `Image::copyUnProcessedChannelsForChannels<float,1,4,4,false,false,false,true>` row lambda (NatronRenderer) |
| 7.0 | `ofxsMaskMixPix<float, 4, 1, true>` (Misc.ofx) |
| 4.4 | `Image::checkForNaNsAndFix` |
| 2.6 | `OFX::Image::getPixelAddress` (Misc.ofx) |
| 1.8 | `internal_exr_apply_zip` (OpenEXR) |
| 1.8 | `deflate_compress_greedy` (libdeflate) |
| 0.9 | `__memcpy_avx_unaligned_erms` (libc) |

Top inclusive, chain:30 hd: `QtConcurrent::ThreadEngineBase::run` 88.6%, `OFX::ImageProcessor::multiThreadFunction` 79.8%, `MapKernel<RectI>` / `forEachCopyUnProcessedRowBand` 7.9%, `tiledRenderingFunctor` / `renderRoIInternal` / `renderRoI` 7.0%, `DefaultRenderFrameRunnable::renderFrame` 5.3%, `Image::checkForNaNsAndFix` 4.4%, `internal_exr_apply_zip` 3.5%. `Image::pixelAt` does not appear (m62base: 6.4%).

hdchain30 thread-state histogram (`sample_states.sh`, 279 samples at 0.1 s plus overhead over one live chain:30 hd, 20-frame run; count of samples by running-thread count, D-state count was 0 in every sample):

| running threads | samples | share |
|---|---|---|
| 0 | 2 | 0.7% |
| 1 | 33 | 11.8% |
| 2 | 6 | 2.2% |
| 3 | 233 | 83.5% |
| 4 | 5 | 1.8% |

Mean running threads 2.74. The window includes about 2 s before rendering starts and the process exit.

### Gate checks

- FAIL: tiny chain 1000 frame >=3x faster than m62base. 0.7266 s -> 0.3203 s, x2.27 faster (needed <=0.242 s).
- PASS: tiny chain 3000 frame under 3 s. 1.1225 s.
- PASS: chain 3000 frame <= ~3.5x chain 1000 frame. 1.1225 / 0.3203 = x3.50.
- PASS: comp 1000 builds and renders. Build 6.81 s, median frame 3.4466 s (September: never finished building).
- PASS: `BENCH_NAMED=0` chain 1000 build within 1.2x of named. 6.932 s / 6.551 s = x1.06 (m62base: x1.38).
- FAIL: chain 1000 build (named) >=5x faster than m62base. 16.77 s -> 6.551 s, x2.56 faster (needed <=3.35 s).
- PASS: HD chain 30 frame improved vs m62base 1.752 s: 1.2958 s (x0.74). PASS: `copyUnProcessedChannels*` below 10% of busy self time: 7.9% (m62base 10.1%), `pixelAt` absent (m62base 6.4%).
- PASS: `copyTLSFromSpawnerThreadInternal` / `cleanupTLSForThread` absent or <2% self time in the chain1000 profile: 0 samples (15 busy thread-samples, so the bound is coarse).
- PASS: tiny wide 1000 and HD chain 30 not slower than 1.5x m62base. wide 1000 x1.04 (0.6223 -> 0.6497 s); HD chain 30 x0.74.
- PASS: no configuration more than 1.5x slower than m62base. `compare.py` flagged nothing; unmatched rows are all faster than September (table above).

### Input for M63 (task-graph scheduler)

HD chain 30 (20 frames, 1.2958 s median frame, parallelism 2.61 from the matrix run): in the live thread-state histogram 274 of 279 samples (98.2%) had fewer than 4 threads running; 83.5% had exactly 3, 11.8% had 1 and 1.8% had 4. A frame never keeps the 4 cores fully busy; the dominant state is 3 running threads.

Split of the per-frame cost in the hdchain30 profile (114 busy thread-samples, share of busy self time): plugin pixel work (Misc.ofx frames: unnamed 36.8%, `void` 23.7%, `ofxsPremult` 8.8%, `ofxsMaskMixPix` 7.0%, `getPixelAddress` 2.6%) is 78.9%. Engine per-image work (row-based unprocessed-channel copy 7.9%, `checkForNaNsAndFix` 4.4%, `aborted` 0.9%, memcpy/fill 0.9%) is about 14%. The EXR writer (zip, deflate, convert) is about 5%. The per-node serial host work (request pass, render-args setup, metadata, identity, cache, TLS) does not register as a self-time function at HD; `engine:other` is 4.4% of busy samples.

Per-node serial host overhead measured directly from the tiny chain, where plugin pixel work is negligible: 0.32 ms per node per frame (chain 1000: 0.3203 s; chain 3000: 0.374 ms per node). HD chain 30 costs 1.2958 s / 30 = 43.2 ms per node per frame, so the host overhead is at most about 0.7% of the HD per-node cost; at HD the remaining per-frame cost is plugin pixel work and image-sized engine passes. In the chain:1000 tiny profile (15 busy thread-samples) plugin render and begin/end frames are 53% and engine/libc frames 47%, dominated by property-set construction (`Property::Set::Set`, 20% inclusive) and malloc/free (33% inclusive).

## M63 start (2026-10-04, 20aa6f102)

Machine: 4-core Intel N100, 15 GB RAM; `build/release` at `20aa6f102` (code identical to `07349f257`; only comments and scripts differ) in the `natron-dev` container, one configuration at a time. Single-frame numbers here are about 1.4-1.5x slower than After M62 on every row, including single-threaded graph builds, in two full runs (the first is kept in `build/bench/contended/`). The host load average was 12-19 with nothing of ours running, so another tenant was using the CPUs. Treat these as the M63-start reference for this machine state and compare M63 results against them, not against After M62, only when the machine is similarly loaded; ratios within one run are unaffected.

Commands run from the repo root (`BENCH_TIMEOUT=3600` throughout):

```
tools/bench/run_matrix.sh m63start-hd hd 3 8 chain:30,100 wide:100 comp:100 mixed:100
tools/bench/run_matrix.sh m63start-tiny tiny 5 0 chain:1000,3000 wide:1000 comp:300
SAMPLER=states tools/bench/profile_run.sh m63start-comp100 120 0.5 BENCH_TOPO=comp BENCH_N=100 BENCH_FRAMES=20 BENCH_RES=hd
SAMPLER=states tools/bench/profile_run.sh m63start-wide100 120 0.5 BENCH_TOPO=wide BENCH_N=100 BENCH_FRAMES=20 BENCH_RES=hd
python3 tools/bench/compare.py build/bench/results-m62after-<hd|tiny>.jsonl build/bench/results-m63start-<hd|tiny>.jsonl
```

Results are in `build/bench/results-m63start-hd.jsonl` and `results-m63start-tiny.jsonl`. All 9 configurations exited 0; the whole run took 954 s.

| topo | n | res | named | settings | build (s) | median frame (s) | parallelism | range frames | range per-frame wall (s) | range_parallelism | RSS before render (MB) |
|---|---|---|---|---|---|---|---|---|---|---|---|
| chain | 30 | hd | True | - | 0.1255 | 2.6371 | 1.95 | 8 | 2.172 | 2.32 | 129 |
| chain | 100 | hd | True | - | 0.4758 | 7.6613 | 2.01 | 8 | 7.162 | 2.21 | 173 |
| wide | 100 | hd | True | - | 0.6591 | 4.888 | 1.9 | 8 | 4.514 | 2.2 | 209 |
| comp | 100 | hd | True | - | 0.4844 | 9.508 | 2.08 | 8 | 8.923 | 2.26 | 195 |
| mixed | 100 | hd | True | - | 0.7435 | 17.3746 | 2.09 | 8 | 16.541 | 2.28 | 190 |
| chain | 1000 | tiny | True | - | 10.0627 | 0.4537 | 1.0 | - | - | - | 730 |
| chain | 3000 | tiny | True | - | 69.3674 | 1.529 | 1.0 | - | - | - | 1967 |
| wide | 1000 | tiny | True | - | 10.9216 | 1.0536 | 1.0 | - | - | - | 1109 |
| comp | 300 | tiny | True | - | 2.3371 | 0.4762 | 1.11 | - | - | - | 358 |

### Against After M62

`compare.py` output (the range columns are absent because the After M62 records have no range):

```
hd:
chain n=30 res=hd named=True       build_s 0.0903->0.1255 x1.39  frame_s 1.296->2.637 x2.04  parallelism 2.61->1.95 x0.75  rss_mb 130->129 x0.99  FLAGGED
chain n=100 res=hd named=True      build_s 0.3123->0.4758 x1.52  frame_s 5.374->7.661 x1.43  parallelism 2.67->2.01 x0.75  rss_mb 173->173 x1.00  FLAGGED
comp n=100 res=hd named=True       build_s 0.3753->0.4844 x1.29  frame_s 6.655->9.508 x1.43  parallelism 2.58->2.08 x0.81  rss_mb 195->195 x1.00
mixed n=100 res=hd named=True      build_s 0.3626->0.7435 x2.05  frame_s 12.24->17.37 x1.42  parallelism 2.54->2.09 x0.82  rss_mb 190->190 x1.00  FLAGGED
wide n=100 res=hd named=True       build_s 0.4378->0.6591 x1.51  frame_s 3.23->4.888 x1.51  parallelism 2.55->1.9 x0.75  rss_mb 209->209 x1.00  FLAGGED

tiny:
chain n=1000 res=tiny named=True   build_s 6.551->10.06 x1.54  frame_s 0.3203->0.4537 x1.42  parallelism 1->1 x1.00  rss_mb 730->730 x1.00  FLAGGED
chain n=3000 res=tiny named=True   build_s 47.01->69.37 x1.48  frame_s 1.123->1.529 x1.36  parallelism 1->1 x1.00  rss_mb 1967->1967 x1.00
comp n=300 res=tiny named=True     build_s 1.318->2.337 x1.77  frame_s 0.2676->0.4762 x1.78  parallelism 1.28->1.11 x0.87  rss_mb 359->358 x1.00  FLAGGED
wide n=1000 res=tiny named=True    build_s 7.05->10.92 x1.55  frame_s 0.6497->1.054 x1.62  parallelism 1->1 x1.00  rss_mb 1110->1109 x1.00  FLAGGED
FLAGGED missing from after: topo=chain n=100 res=tiny named=True settings=''
FLAGGED missing from after: topo=comp n=1000 res=tiny named=True settings=''
FLAGGED missing from after: topo=wide n=3000 res=tiny named=True settings=''
```

The "missing" rows are configurations After M62 ran that this baseline does not (chain 100, comp 1000, wide 3000 tiny). Every present row is 1.3-2.0x slower and many are flagged at 1.5, uniformly across build time, single-threaded tiny frames and HD frames, which points at the machine and not the code.

### Occupancy

`build/bench/states-m63start-comp100.txt` and `states-m63start-wide100.txt`: HD single-frame run (20 frames), 120 samples at 0.5 s (first 60 s of the run). Columns are samples, running threads, uninterruptible threads.

```
comp 100 hd:                 wide 100 hd:
     38 1 0                       1 0 0
     26 2 0                      42 1 0
     55 3 0                      15 2 0
                                 61 3 0
                                  1 4 0
```

Mean running threads: comp 2.14, wide 2.16. Share of samples at 4 running threads: comp 0%, wide 0.8%. Three threads were the ceiling in practice on both graphs.

## After M63 (2026-10-04, e0ae0a582)

Machine: 4-core Intel N100, 15 GB RAM; `build/release` at `e0ae0a582` in the `natron-dev` container, one configuration at a time. Every matrix, states and stack run was started only after `/proc/loadavg` (1-minute) read below 1.5; the value seen before each run is listed. Modes are selected with `BENCH_SETTINGS=renderSchedulerMode=0` (Legacy) and `=1` (Task graph); `compare.py` keys on `settings`, so the modes were compared by hand. The machine was quiet (unlike the invalid M63-start section), and Legacy matches After M62 within noise.

Load before each run: HD legacy 0.73, tiny legacy 0.91, HD taskgraph 1.05, tiny taskgraph 1.22, first occupancy set (the comp/wide runs of it were overwritten by a script naming bug and rerun, see below) 0.95-1.26, P=8 sweep 1.17, P=16 sweep 1.41, pixel renders 1.07 / 1.23 / 1.19 / 1.08, occupancy rerun legacy comp 0.14, wide 1.35, chain 1.26, taskgraph comp 1.03, wide 1.36, chain 1.10, stack profiles comp 1.20, wide 1.45.

Commands run from the repo root (`BENCH_TIMEOUT=3600` throughout; `<M>` is 0 for legacy and 1 for taskgraph):

```
BENCH_SETTINGS=renderSchedulerMode=<M> tools/bench/run_matrix.sh m63after-<legacy|taskgraph>-hd hd 3 8 chain:30,100 wide:100 comp:100 mixed:100
BENCH_SETTINGS=renderSchedulerMode=<M> tools/bench/run_matrix.sh m63after-<legacy|taskgraph>-tiny tiny 5 0 chain:1000,3000 wide:1000 comp:300
SAMPLER=states tools/bench/profile_run.sh m63after-<mode>-<comp|wide>100 120 0.5 BENCH_TOPO=<comp|wide> BENCH_N=100 BENCH_FRAMES=20 BENCH_RES=hd BENCH_SETTINGS=renderSchedulerMode=<M>
SAMPLER=states tools/bench/profile_run.sh m63after-<mode>-chain30r8 120 0.5 BENCH_TOPO=chain BENCH_N=30 BENCH_FRAMES=1 BENCH_RANGE=8 BENCH_RES=hd BENCH_SETTINGS=renderSchedulerMode=<M>
(same chain run again at interval 0.1 as ...-chain30r8-fine, because the 0.5 s run ends after 6-8 s)
BENCH_SETTINGS="renderSchedulerMode=1;renderThreads=<8|16>" tools/bench/run_matrix.sh m63after-taskgraph-p<8|16> hd 3 0 comp:100 wide:100
BENCH_FRAMES=0 BENCH_WORK=build/bench/pix/<legacy|tg4|tg8|tg16> graph_bench.py (comp 100 hd, frame 1 only) in each configuration, then cmp
tools/bench/profile_run.sh m63after-tg-<comp|wide>100 60 0.5 BENCH_TOPO=<comp|wide> BENCH_N=100 BENCH_FRAMES=20 BENCH_RES=hd BENCH_SETTINGS=renderSchedulerMode=1
```

Results: `build/bench/results-m63after-{legacy,taskgraph}-{hd,tiny}.jsonl`, `results-m63after-taskgraph-p{8,16}.jsonl`. All configurations exited 0. The whole run (first pass 2271 s plus the 876 s rerun) took about 53 minutes. The first occupancy and stack runs for comp and wide wrote to a shared file name (a `$c100` shell typo), so only wide survived; the rerun produced `states-m63after-<mode>-{comp,wide}100.txt` and `samples-m63after-tg-{comp,wide}100.txt`.

### HD (3 timed frames; range of 8 frames)

Ratio is taskgraph / legacy (below 1 is faster for taskgraph). Parallelism and RSS columns read legacy / taskgraph.

| topo | n | build s (L / T) | legacy frame s | taskgraph frame s | ratio | parallelism | range per-frame s (L / T) | range ratio | RSS before MB |
|---|---|---|---|---|---|---|---|---|---|
| chain | 30 | 0.093 / 0.092 | 0.9939 | 1.5114 | 1.52 | 3.17 / 2.62 | 0.847 / 1.610 | 1.90 | 129 / 129 |
| chain | 100 | 0.315 / 0.304 | 4.9201 | 5.2390 | 1.06 | 3.26 / 2.65 | 4.610 / 5.143 | 1.12 | 172 / 172 |
| wide | 100 | 0.476 / 0.465 | 3.1868 | 3.0666 | 0.96 | 2.91 / 3.30 | 2.907 / 2.880 | 0.99 | 208 / 208 |
| comp | 100 | 0.384 / 0.382 | 6.2120 | 6.2841 | 1.01 | 3.07 / 2.64 | 5.723 / 5.823 | 1.02 | 194 / 194 |
| mixed | 100 | 0.357 / 0.378 | 10.9764 | 12.0348 | 1.10 | 3.08 / 2.49 | 10.453 / 11.381 | 1.09 | 189 / 189 |

The chain 30 taskgraph row is noisy: the 1-frame rerun in the occupancy session gave 1.135 s frame and 0.995 s per range frame against 0.976 s and 0.886 s legacy (ratios 1.16 and 1.12). Three timed frames per config is a small sample; frame-to-frame variation inside the 20-frame runs is up to 2x on wide (see below).

### Tiny (5 timed frames, no range)

| topo | n | build s (L / T) | legacy frame s | taskgraph frame s | ratio | parallelism (L / T) | RSS before MB |
|---|---|---|---|---|---|---|---|
| chain | 1000 | 6.51 / 6.53 | 0.3320 | 0.3234 | 0.97 | 1.00 / 1.01 | 729 / 729 |
| chain | 3000 | 46.74 / 46.72 | 1.0712 | 1.0267 | 0.96 | 1.00 / 1.01 | 1966 / 1966 |
| wide | 1000 | 7.03 / 7.02 | 0.6805 | 0.5178 | 0.76 | 1.00 / 1.44 | 1108 / 1109 |
| comp | 300 | 1.32 / 1.36 | 0.2497 | 0.2169 | 0.87 | 1.26 / 1.55 | 357 / 357 |

### Legacy against After M62

`compare.py results-m62after-hd.jsonl results-m63after-legacy-hd.jsonl` matches nothing (After M62 rows have `settings=''`, these have `renderSchedulerMode=0`), so the median frame was compared by hand:

| config | After M62 s | M63 legacy s | ratio |
|---|---|---|---|
| chain 30 hd | 1.2958 | 0.9939 | 0.77 |
| chain 100 hd | 5.3744 | 4.9201 | 0.92 |
| wide 100 hd | 3.2296 | 3.1868 | 0.99 |
| comp 100 hd | 6.6549 | 6.2120 | 0.93 |
| mixed 100 hd | 12.2405 | 10.9764 | 0.90 |
| chain 1000 tiny | 0.3203 | 0.3320 | 1.04 |
| chain 3000 tiny | 1.1225 | 1.0712 | 0.95 |
| wide 1000 tiny | 0.6497 | 0.6805 | 1.05 |
| comp 300 tiny | 0.2676 | 0.2497 | 0.93 |

### Occupancy

`SAMPLER=states`, HD, single frame repeated 20 times (comp, wide) or one warm frame, one timed frame and an 8-frame range (chain 30). 120 samples at 0.5 s; runs that ended earlier have fewer samples. Histograms are samples by running-thread count; D-state threads were 0 in every sample. Mean includes any 0-1 thread samples at the ends of a run.

| run | samples | 1 | 2 | 3 | 4 | 5+ | mean running | share at 4 |
|---|---|---|---|---|---|---|---|---|
| legacy comp 100 | 120 | 43 | 7 | 3 | 67 | 0 | 2.78 | 55.8% |
| taskgraph comp 100 | 120 | 17 | 8 | 89 | 6 | 0 | 2.70 | 5.0% |
| legacy wide 100 | 105 | 44 | 6 | 2 | 53 | 0 | 2.61 | 50.5% |
| taskgraph wide 100 | 97 | 11 | 7 | 19 | 59 | 1 | 3.33 | 60.8% |
| legacy chain 30 range 8 (0.5 s) | 12 | 0 | 2 | 4 | 6 | 0 | 3.33 | 50.0% |
| taskgraph chain 30 range 8 (0.5 s) | 15 | 1 | 5 | 3 | 5 | 1 (10) | 3.33 | 33.3% |
| legacy chain 30 range 8 (0.1 s) | 51 | 0 | 8 | 5 | 34 | 4 | 3.73 | 66.7% |
| taskgraph chain 30 range 8 (0.1 s) | 63 | 3 | 22 | 14 | 23 | 1 | 2.95 | 36.5% |

Task graph keeps comp at exactly 3 running threads (89 of 120 samples) and rarely reaches 4; wide reaches 4 in 61% of samples. On chain 30 the Task graph is below legacy (2.95 against 3.73), the opposite of the intent. The 1-sample 10-thread reading in the 0.5 s taskgraph chain run is a transient. In the 20-frame wide runs frame time is bimodal (about 1.7 s for the first 4 frames, then about 3.2 s) in both modes' 20-frame runs and in the P=8/16 and stack runs; the 3-frame matrix rows are all in the slow mode.

### Pool-size sweep (Task graph, HD, 3 timed frames)

| P | comp frame s | comp rss_peak MB | wide frame s | wide rss_peak MB | pixels identical (comp, frame 1) |
|---|---|---|---|---|---|
| 4 (default) | 6.2841 | 3794 | 3.0666 | 1220 | yes (vs legacy) |
| 8 | 5.9640 | 1932 | 2.9715 | 1371 | yes |
| 16 | 3.8314 | 2395 | 2.9917 | 1926 | yes |

Pixel check: one frame of comp 100 HD rendered in Legacy and Task graph at P=4, 8 and 16 (uncompressed EXR, 294054 bytes each, under `build/bench/pix/`). `cmp -l` against legacy shows exactly 2 differing bytes per file, at offsets 67-70 inside the `capDate` header string; every pixel byte is identical. The comp peak RSS at P=4 (3794 MB, and 3655 MB legacy) is higher than at P=8/16, so peak RSS on comp is not monotonic in P; it varies by GB between runs.

### Gate checks

- FAIL: comp 100 HD Task graph mean running threads >= 3.2. 2.70 (89 of 120 samples at exactly 3; 5% at 4).
- PASS: wide 100 HD Task graph mean running threads >= 3.2. 3.33.
- FAIL: comp 100 HD single frame Task graph <= 0.8x Legacy. 6.2841 / 6.2120 = x1.01 (occupancy run: 6.2369 / 6.0039 = x1.04).
- FAIL: wide 100 HD single frame Task graph <= 0.8x Legacy. 3.0666 / 3.1868 = x0.96 (occupancy run: 2.9646 / 3.0774 = x0.96).
- FAIL: HD chain 30 Task graph <= 1.1x Legacy. 1.5114 / 0.9939 = x1.52 (noisy; occupancy rerun x1.16).
- PASS: HD chain 100 <= 1.1x. 5.2390 / 4.9201 = x1.06.
- PASS: tiny chain 1000 <= 1.1x. 0.3234 / 0.3320 = x0.97. PASS: tiny chain 3000 <= 1.1x. 1.0267 / 1.0712 = x0.96.
- FAIL: chain 30 HD range 8 per-frame wall Task graph <= 0.85x Legacy. 1.610 / 0.847 = x1.90 (occupancy rerun: 0.995 / 0.886 = x1.12).
- FAIL: mixed 100 HD Task graph <= 1.0x. 12.0348 / 10.9764 = x1.10.
- PASS: P=8/16 sweep pixels identical (only the `capDate` header seconds differ).
- PASS (with a note): peak RSS growth <= ~66 MB per added pool thread. Against P=4: wide +151 MB at P=8 (38 MB/thread), +706 MB at P=16 (59 MB/thread); comp falls (3794 -> 1932 -> 2395). Between P=8 and P=16 alone, wide grows 555 MB = 69 MB/thread and comp 463 MB = 58 MB/thread, so the wide step slightly exceeds 66.
- PASS: Legacy vs After M62, no row slower than 1.15x. Worst 1.05 (wide 1000 tiny); chain 1000 tiny 1.04.

### Input for M64

`samples-m63after-tg-comp100.txt` and `samples-m63after-tg-wide100.txt` (Task graph, HD, 20 frames, 60 eu-stack samples; eu-stack stops the process, so absolute concurrency is understated).

comp 100: 406 busy thread-samples. 65.5% of them (266) are `gomp_barrier_wait_end` in libgomp threads, i.e. OpenMP workers spinning in the CImg plugins' parallel regions; they are not Natron pool threads and are counted as running by `sample_states.sh` too, which inflates comp's 3-thread occupancy. Excluding them (140 busy samples): plugin render pixel work 79 (56%: Misc.ofx `ofxsMaskMixPix`, transform, filter, CImg), plugin other (begin/end/props and ImageProcessor glue) 47 (34%), engine per-image passes 14 (10%: `checkForNaNsAndFix`, alloc/fill, `copyUnProcessed`), engine other (host overhead: request pass, scheduler, metadata) about 0 in samples. Of the blocked samples, 60 of 63 are the writer waiting in `FrameFuture::wait`.

wide 100: 190 busy thread-samples. plugin render 149 (78.4%; `ofxsMaskMixPix` 24.7% self, other Misc.ofx frames 56%), engine image alloc/fill and NaN passes 22 (11.6%; `checkForNaNsAndFix` 6.8% self), plugin other 17 (8.9%), engine other (host overhead) 1 (0.5%), libc 1 (0.5%). 56 of 58 blocked samples are `FrameFuture::wait`.

So at HD host overhead is negligible in both graphs and the remaining levers are the plugin pixel loops (about 80-95% of non-spin busy time), the per-image NaN/copy passes (10-12%), and keeping the pool fed: comp sits at 3 running threads with an additional OpenMP spin pool competing for the 4 cores. Worth checking in M64 whether `OMP_WAIT_POLICY=passive` or `OMP_NUM_THREADS` coordination changes comp's occupancy and frame time.

## After admission fix (2026-10-04, 159da69d0)

Machine: 4-core Intel N100, 15 GB RAM; `build/release` at `159da69d0` in the `natron-dev` container, one configuration at a time, with the harness defaults: before each configuration the 1-minute load average must be below 0.5, then a 60 s sleep. The load seen at that point is in the table below (all 0.21-0.49); `cpu_khz_mean` is the mean over all four CPUs, sampled every 0.5 s while the configuration ran (including graph build, and for the HD matrix runs the extra stats render described below). Modes: `BENCH_SETTINGS=renderSchedulerMode=0` (Legacy) and `=1` (Task graph). The whole session took 4831 s (80.5 min), every configuration exited 0.

Commands (repo root; `BENCH_TIMEOUT=3600`; `<M>` is 0 for legacy and 1 for taskgraph; the HD and tiny matrices and the states runs had `BENCH_RENDER_STATS=1`):

```
BENCH_SETTINGS=renderSchedulerMode=<M> tools/bench/run_matrix.sh m63fix-<legacy|taskgraph>-hd hd 3 8 chain:30,100 wide:100 comp:100 mixed:100
BENCH_SETTINGS=renderSchedulerMode=<M> tools/bench/run_matrix.sh m63fix-<legacy|taskgraph>-tiny tiny 5 0 chain:1000 wide:1000 comp:300
SAMPLER=states tools/bench/profile_run.sh m63fix-<mode>-<comp|wide>100 120 0.5 BENCH_TOPO=<comp|wide> BENCH_N=100 BENCH_FRAMES=6 BENCH_RES=hd BENCH_SETTINGS=renderSchedulerMode=<M>
BENCH_SETTINGS="renderSchedulerMode=1;renderThreads=<8|16>" tools/bench/run_matrix.sh m63fix-taskgraph-p<8|16> hd 3 0 comp:100 wide:100
OMP_WAIT_POLICY=passive OMP_DISPLAY_ENV=true BENCH_SETTINGS=renderSchedulerMode=1 tools/bench/run_matrix.sh m63fix-omp-passive hd 3 0 comp:100
OMP_THREAD_LIMIT=1 BENCH_SETTINGS=renderSchedulerMode=<M> tools/bench/run_matrix.sh m63fix-omp-limit1-<legacy|taskgraph> hd 3 0 comp:100
BENCH_SETTINGS="renderSchedulerMode=1;threadsPerEffect=1" tools/bench/run_matrix.sh m63fix-tpe1 hd 3 0 comp:100
BENCH_SETTINGS="renderSchedulerMode=1;renderThreads=16;threadsPerEffect=4" tools/bench/run_matrix.sh m63fix-p16-tpe4 hd 3 0 comp:100
tools/bench/profile_run.sh m63fix-tg-comp100 60 0.5 BENCH_TOPO=comp BENCH_N=100 BENCH_FRAMES=6 BENCH_RES=hd BENCH_SETTINGS=renderSchedulerMode=1
python3 tools/bench/analyze_stacks.py build/bench/samples-m63fix-tg-comp100.txt
```

Results: `build/bench/results-m63fix-*.jsonl`, `states-m63fix-*.txt`, `samples-m63fix-tg-comp100.txt`, `freq-m63fix-*.txt`.

`max_concurrent_tasks` and `tasks_run` come from a new `BENCH_RENDER_STATS=1` option of `graph_bench.py`: `app.render` hard-codes `useRenderStats = false`, so after the timed frames the script saves the project and renders frame 2 of it in a second NatronRenderer process with `--render-stats -w`, then reads `Tasks run` and `Max concurrent tasks` from the `-stats.txt` file. It is a separate, cold, single-frame render (and extends the freq log of that configuration by a few seconds); Legacy records `0`. `run_matrix.sh` forwards `BENCH_RENDER_STATS` into the container. The HD frame times below are not affected, since the extra render follows them.

Load before each configuration: HD legacy chain 30 0.43, chain 100 0.49, wide 0.48, comp 0.49, mixed 0.47; HD taskgraph 0.47, 0.47, 0.47, 0.47, 0.46; tiny legacy 0.48, 0.47, 0.49; tiny taskgraph 0.33, 0.31, 0.39; occupancy legacy comp 0.21, taskgraph comp 0.49, legacy wide 0.48, taskgraph wide 0.47; P=8 comp 0.47, wide 0.48; P=16 comp 0.49, wide 0.49; OMP passive 0.48, limit1 legacy 0.48, limit1 taskgraph 0.49, tpe1 0.49, P16+tpe4 0.47; stack profile 0.46.

### HD (3 timed frames; range of 8 frames) and tiny (5 timed frames)

Ratio is taskgraph / legacy of the median frame (below 1 is faster for taskgraph). Parallelism, RSS and clock read legacy / taskgraph. `max concurrent tasks` is the Task graph value (chain and mixed are serial graphs, so 1 is the maximum possible).

| topo | n | build s (L / T) | legacy frame s | taskgraph frame s | ratio | parallelism (L / T) | range per-frame s (L / T) | range ratio | RSS before MB | max concurrent tasks (tasks run) | cpu_khz_mean MHz (L / T) |
|---|---|---|---|---|---|---|---|---|---|---|---|
| chain | 30 hd | 0.097 / 0.096 | 1.0485 | 1.1217 | 1.07 | 3.14 / 2.56 | 0.907 / 0.987 | 1.09 | 130 / 130 | 1 (32) | 2610 / 2633 |
| chain | 100 hd | 0.308 / 0.317 | 3.0160 | 3.4686 | 1.15 | 3.29 / 2.66 | 4.609 / 4.934 | 1.07 | 174 / 173 | 1 (102) | 2020 / 2126 |
| wide | 100 hd | 0.463 / 0.498 | 1.9477 | 1.6945 | 0.87 | 2.94 / 3.30 | 2.318 / 2.272 | 0.98 | 210 / 209 | 4 (99) | 2201 / 2104 |
| comp | 100 hd | 0.389 / 0.383 | 3.9560 | 4.1545 | 1.05 | 3.09 / 2.66 | 5.730 / 5.846 | 1.02 | 195 / 195 | 4 (103) | 2002 / 2063 |
| mixed | 100 hd | 0.367 / 0.363 | 9.9440 | 11.7099 | 1.18 | 3.08 / 2.48 | 10.604 / 11.254 | 1.06 | 191 / 191 | 1 (102) | 1925 / 2100 |
| chain | 1000 tiny | 6.549 / 6.588 | 0.3272 | 0.3332 | 1.02 | 1.00 / 1.01 | - | - | 730 / 730 | 1 (1002) | 2607 / 2654 |
| wide | 1000 tiny | 6.976 / 7.025 | 0.6394 | 0.4526 | 0.71 | 1.00 / 1.48 | - | - | 1110 / 1110 | 4 (999) | 2647 / 2645 |
| comp | 300 tiny | 1.305 / 1.313 | 0.2503 | 0.2156 | 0.86 | 1.27 / 1.56 | - | - | 359 / 359 | 4 (304) | 2351 / 2291 |

No counterpart pair differs by more than 10% in `cpu_khz_mean` (largest: mixed HD, 1925 vs 2100 MHz, +9.1%). The HD rows still throttle inside a configuration: the three timed frames run mostly at full clock, the 8-frame range after them does not (mixed legacy frames 7.52, 9.94, 11.06 s show it), so the range columns are not comparable to the frame columns. These HD frame times are lower than After M63's because that section's configurations started hot (comp legacy 6.21 s there, 3.96 s here).

Task graph now reaches 4 concurrent tasks (the pool size) on wide and comp, up from the 3 seen in the occupancy runs of After M63; chain and mixed cannot go above 1.

### Legacy against After M62

Median frame of Legacy now against After M62 (`settings=''`; After M62 was not cooled down and has no clock log, so it ran partly throttled and the ratio mostly measures the cooldown):

| config | After M62 s | legacy now s | ratio |
|---|---|---|---|
| chain 30 hd | 1.2958 | 1.0485 | 0.81 |
| chain 100 hd | 5.3744 | 3.0160 | 0.56 |
| wide 100 hd | 3.2296 | 1.9477 | 0.60 |
| comp 100 hd | 6.6549 | 3.9560 | 0.59 |
| mixed 100 hd | 12.2405 | 9.9440 | 0.81 |
| chain 1000 tiny | 0.3203 | 0.3272 | 1.02 |
| wide 1000 tiny | 0.6497 | 0.6394 | 0.98 |
| comp 300 tiny | 0.2676 | 0.2503 | 0.94 |

### Occupancy

`SAMPLER=states`, HD, 6 timed frames of one frame number plus the warm frame, 120 samples requested at 0.5 s; the runs end before that (the sampler stops with the process), so sample counts are 16-66. Histograms are samples by running-thread count; D-state threads were 0 in every sample. Mean includes the 0-1 thread samples at the ends of the run.

| run | samples | 1 | 2 | 3 | 4 | mean running | share at 4 | frame s |
|---|---|---|---|---|---|---|---|---|
| legacy comp 100 | 64 | 17 | 1 | 2 | 44 | 3.14 | 68.8% | 3.96 4.00 4.00 6.38 6.42 6.89 |
| taskgraph comp 100 | 66 | 9 | 10 | 44 | 3 | 2.62 | 4.5% | 4.21 4.25 4.46 6.49 6.49 6.29 |
| legacy wide 100 | 22 | 15 | 2 | 0 | 5 | 1.77 | 22.7% | 1.98 1.99 1.94 2.00 1.96 1.97 |
| taskgraph wide 100 | 16 | 1 | 2 | 3 | 10 | 3.38 | 62.5% | 1.60 1.58 1.57 1.58 1.54 1.56 |

The comp runs exceed the ~12 s throttling window: frames 4-6 take about 6.4 s against about 4.0-4.4 s for frames 1-3, in both modes, so the samples mix full-clock and throttled seconds. The wide runs (11-12 s) stay inside it, but with 16-22 samples (the 1-thread samples are the graph-build tail and process exit) the legacy wide mean is dominated by those ends. Even with `max_concurrent_tasks` at 4, the comp occupancy stays at 3 running threads in 44 of 66 samples (4 only 3 times): the Task graph pool keeps 3-4 tasks admitted, but the sampled state is 3 running threads.

### Pool-size sweep (Task graph, HD, 3 timed frames, no range)

The P=4 rows are from the matrix above (which also ran a range afterwards). Pixel identity was not rechecked.

| P | comp frame s | ratio to P=4 | comp rss_peak MB | comp khz_mean MHz | wide frame s | ratio to P=4 | wide rss_peak MB | wide khz_mean MHz |
|---|---|---|---|---|---|---|---|---|
| 4 (default) | 4.1545 | 1.00 | 3631 | 2063 | 1.6945 | 1.00 | 1267 | 2104 |
| 8 | 3.7983 | 0.91 | 1809 | 2626 | 1.5573 | 0.92 | 1425 | 2377 |
| 16 | 3.7413 | 0.90 | 2307 | 2690 | 1.5495 | 0.91 | 2149 | 2413 |

FLAG: the P=4 rows' `cpu_khz_mean` is 13-30% below the P=8/16 rows' (the P=4 configurations also ran the 8-frame range and the stats render, which throttle the average); the frame times themselves come from the first, full-clock frames of each run, but the sweep is not a clean like-for-like comparison. The three timed frames of each sweep run are within 3% of each other.

### OpenMP and per-effect thread experiments (HD comp 100, 3 timed frames, no range)

`OMP_DISPLAY_ENV=true` printed the libgomp banner into the log (`OPENMP DISPLAY ENVIRONMENT BEGIN ... OMP_WAIT_POLICY = 'PASSIVE'`). Ratio is to the default Task graph row (4.1545 s, from the matrix, 2063 MHz); the limit1 legacy row is also given against Legacy (3.9560 s).

| config | frame s | ratio | frames | parallelism | khz_mean MHz |
|---|---|---|---|---|---|
| taskgraph default (P=4) | 4.1545 | 1.00 | 4.154 4.154 4.318 | 2.66 | 2063 (flag: has range) |
| taskgraph `OMP_WAIT_POLICY=passive` | 4.4176 | 1.06 | 4.263 4.418 6.114 | 2.58 | 2538 |
| legacy `OMP_THREAD_LIMIT=1` | 4.4209 | 1.06 (1.12 vs legacy 3.9560) | 4.417 4.422 4.421 | 2.64 | 2695 |
| taskgraph `OMP_THREAD_LIMIT=1` | 4.3493 | 1.05 | 4.349 4.287 4.671 | 2.53 | 2647 |
| taskgraph `threadsPerEffect=1` | 6.8435 | 1.65 | 6.844 6.818 7.940 | 1.45 | 2700 |
| taskgraph `renderThreads=16;threadsPerEffect=4` | 3.7072 | 0.89 | 3.707 3.682 3.744 | 3.21 | 2636 |

Reading: `OMP_WAIT_POLICY=passive` did not help (its third frame is a throttling outlier; the first two are 4.26 and 4.42 s). `OMP_THREAD_LIMIT=1` slows Legacy by 12% and the Task graph by 5%, so Legacy depends more on OpenMP threads than the Task graph does, but neither falls much, which means the libgomp threads were not what filled the cores. `threadsPerEffect=1` is much slower (parallelism 1.45): the pool then only helps where branches are independent. P=16 with 4 threads per effect is the fastest comp configuration measured (0.89x). The OMP and tpe rows ran at a higher mean clock than the default row (flag).

### Stack profile (Task graph, HD comp 100, 6 timed frames, 60 eu-stack samples)

`samples-m63fix-tg-comp100.txt`; load before 0.46, `cpu_khz_mean` 2244 MHz. 54 samples, 23.3 threads per sample (the process holds many parked libgomp and pool threads). gomp barrier frames count as idle now. Split of 1256 thread-samples: idle 85.0% (1068), busy 10.7% (134), blocked inside a render 4.3% (54; 53 of them the writer in `FrameFuture::wait`, 1 in `parallelForOnGlobalPool`). Mean busy threads per sample 2.48 (eu-stack stops the process, so this is understated). Busy activity: plugin render 51.5%, plugin other 38.8%, engine image alloc/fill 9.7%.

Top busy self time: unresolved `[Misc.ofx]` frames 29.9%; `ofxsMaskMixPix<float,4,1,true>` (Misc.ofx) 14.9%; `void [Misc.ofx]` 9.0%; `ofxsFilterInterpolate2D<float,4,...>` 8.2%; `CImg::_cimg_recursive_apply` (vanvliet blur) 6.7%; a `std::_Function_handler` in NatronRenderer 5.2%; `Natron::Image::checkForNaNsAndFix` 4.5%; `Transform3x3Processor` 3.7%; `OFX::Image::getPixelAddress` 3.7%; `CImgFilterPluginHelper` 3.0%; `ofxsPremult`/`ofxsUnPremult` 2.2% each. `ImageProcessor::multiThreadFunction` appears in 75.4% of busy samples, `PoolParallelForDetail::drain` in 64.9% and `RenderScheduler::runOneTask` in 57.5%; `gomp_thread_start` in only 4.5%, so the OpenMP spin that dominated the After M63 profile (65.5% of busy samples) is gone from the busy set.

### Gate checks

- FAIL: comp 100 HD Task graph mean running threads >= 3.2. 2.62 (44 of 66 samples at exactly 3; 4.5% at 4). Max concurrent tasks was 4.
- PASS: wide 100 HD Task graph mean running threads >= 3.2. 3.38 (16 samples).
- FAIL: comp 100 HD single frame Task graph <= 0.8x Legacy. 4.1545 / 3.9560 = x1.05.
- FAIL: wide 100 HD single frame Task graph <= 0.8x Legacy. 1.6945 / 1.9477 = x0.87 (tiny wide 1000 is x0.71).
- PASS: HD chain 30 Task graph <= 1.1x Legacy. 1.1217 / 1.0485 = x1.07.
- FAIL: HD chain 100 <= 1.1x. 3.4686 / 3.0160 = x1.15 (range per-frame x1.07).
- PASS: tiny chain 1000 <= 1.1x. 0.3332 / 0.3272 = x1.02.
- FAIL: chain 30 HD range 8 per-frame wall Task graph <= 0.85x Legacy. 0.987 / 0.907 = x1.09.
- FAIL: mixed 100 HD Task graph <= 1.0x. 11.7099 / 9.9440 = x1.18 (range per-frame x1.06).
- SKIPPED: P=8/16 sweep pixels identical (done in After M63).
- PASS (with a note): peak RSS growth <= ~66 MB per added pool thread. Wide against P=4: +158 MB at P=8 (40 MB/thread), +882 MB at P=16 (74 MB/thread; 90 MB/thread between P=8 and P=16, over the limit). Comp falls (3631 -> 1809 -> 2307).
- PASS: Legacy vs After M62, no row slower than 1.15x. Worst 1.02 (chain 1000 tiny); the HD rows are 0.56-0.81 because After M62 ran without cooldown.

## After thread budget (2026-10-04, 2db83845a)

Machine: 4-core Intel N100, 15 GB RAM; `build/release` at `2db83845a` in the `natron-dev` container, one configuration at a time, harness defaults (1-minute load average below 0.5, then a 60 s sleep). Modes: `BENCH_SETTINGS=renderSchedulerMode=0` (Legacy) and `=1` (Task graph); every configuration exited 0. The whole session took 5560 s (92.7 min), driven by `build/bench/m63final.sh`. Changes since After admission fix: a scheduler-owned per-task thread budget (a lone task gets the pool capped at cores, P tasks get 1 each; the OFX suite, host frame threading and CImg's OpenMP team obey it), feeders opened only while the ready set cannot fill the pool, helpers queued just above node tasks, and the hygiene fixes (stats off the hot path, same-key deferral across frames, failed tasks abort siblings).

Load seen at the end of each cooldown (all below 0.5): HD legacy chain 30 0.47, chain 100 0.47, wide 0.48, comp 0.49, mixed 0.48; HD taskgraph 0.46, 0.47, 0.47, 0.48, 0.49; tiny legacy 0.49, 0.36, 0.30; tiny taskgraph 0.23, 0.44, 0.44; occupancy legacy comp 0.33, wide 0.48, chain 0.48; taskgraph comp 0.46, wide 0.49, chain 0.48; sweep P=4 comp 0.47, wide 0.46; P=8 comp 0.47, wide 0.49; P=16 comp 0.49, wide 0.48; stack profile 0.46. `cpu_khz_mean` per run is in the tables (HD and tiny) and below (sweep, occupancy, stack).

Commands (repo root; `BENCH_TIMEOUT=3600`; `<M>` is 0 for legacy and 1 for taskgraph; `BENCH_RENDER_STATS=1` on the Task graph matrices only):

```
BENCH_SETTINGS=renderSchedulerMode=<M> tools/bench/run_matrix.sh m63final-<legacy|taskgraph>-hd hd 3 8 chain:30,100 wide:100 comp:100 mixed:100
BENCH_SETTINGS=renderSchedulerMode=<M> tools/bench/run_matrix.sh m63final-<legacy|taskgraph>-tiny tiny 5 0 chain:1000 wide:1000 comp:300
SAMPLER=states tools/bench/profile_run.sh m63final-<mode>-<comp|wide>100 120 0.5 BENCH_TOPO=<comp|wide> BENCH_N=100 BENCH_FRAMES=6 BENCH_RES=hd BENCH_SETTINGS=renderSchedulerMode=<M>
SAMPLER=states tools/bench/profile_run.sh m63final-<mode>-chain30 120 0.5 BENCH_TOPO=chain BENCH_N=30 BENCH_FRAMES=6 BENCH_RANGE=8 BENCH_RES=hd BENCH_SETTINGS=renderSchedulerMode=<M>
BENCH_SETTINGS=renderSchedulerMode=1 tools/bench/run_matrix.sh m63final-sweep4 hd 3 0 comp:100 wide:100
BENCH_SETTINGS="renderSchedulerMode=1;renderThreads=<8|16>" tools/bench/run_matrix.sh m63final-p<8|16> hd 3 0 comp:100 wide:100
tools/bench/profile_run.sh m63final-tg-comp100 60 0.5 BENCH_TOPO=comp BENCH_N=100 BENCH_FRAMES=6 BENCH_RES=hd BENCH_SETTINGS=renderSchedulerMode=1
python3 tools/bench/analyze_stacks.py build/bench/samples-m63final-tg-comp100.txt
```

Results: `build/bench/results-m63final-*.jsonl`, `states-m63final-*.txt`, `samples-m63final-tg-comp100.txt`, `freq-m63final-*.txt`.

### HD (3 timed frames; range of 8 frames) and tiny (5 timed frames)

Ratio is taskgraph / legacy of the median frame. Parallelism, RSS and clock read legacy / taskgraph. `max concurrent tasks` is the Task graph value from the separate stats pass.

| topo | n | build s (L / T) | legacy frame s | taskgraph frame s | ratio | parallelism (L / T) | range per-frame s (L / T) | range ratio | RSS before MB | max concurrent tasks (tasks run) | cpu_khz_mean MHz (L / T) |
|---|---|---|---|---|---|---|---|---|---|---|---|
| chain | 30 hd | 0.095 / 0.094 | 1.0460 | 1.0125 | 0.97 | 3.03 / 3.09 | 0.890 / 0.864 | 0.97 | 130 / 130 | 1 (32) | 2560 / 2598 |
| chain | 100 hd | 0.309 / 0.309 | 3.3652 | 3.0829 | 0.92 | 2.95 / 3.24 | 4.751 / 4.581 | 0.96 | 173 / 173 | 1 (102) | 1985 / 2021 |
| wide | 100 hd | 0.463 / 0.464 | 1.9467 | 1.5406 | 0.79 | 2.94 / 3.57 | 2.395 / 2.175 | 0.91 | 209 / 209 | 4 (99) | 2186 / 2154 |
| comp | 100 hd | 0.387 / 0.387 | 3.9715 | 3.6881 | 0.93 | 3.10 / 3.23 | 5.706 / 5.516 | 0.97 | 195 / 195 | 4 (103) | 2004 / 1944 |
| mixed | 100 hd | 0.374 / 0.365 | 10.9741 | 10.4686 | 0.95 | 3.08 / 3.00 | 10.543 / 10.593 | 1.00 | 190 / 190 | 1 (102) | 1914 / 1918 |
| chain | 1000 tiny | 6.509 / 6.517 | 0.3254 | 0.3980 | 1.22 | 1.00 / 1.01 | - | - | 730 / 730 | 1 (1002) | 2480 / 2612 |
| wide | 1000 tiny | 6.979 / 7.001 | 0.6354 | 0.4952 | 0.78 | 1.00 / 1.57 | - | - | 1110 / 1110 | 4 (999) | 2604 / 2665 |
| comp | 300 tiny | 1.327 / 1.308 | 0.2535 | 0.2087 | 0.82 | 1.27 / 1.59 | - | - | 359 / 359 | 4 (304) | 2269 / 2355 |

No counterpart pair differs by more than 10% in `cpu_khz_mean` (largest: tiny chain 1000, +5.3%, Task graph higher). The frame columns are the median of three; for HD comp, wide and chain the three frames are within 5% of each other, for mixed the frames throttle (legacy 7.26, 10.97, 11.38 s; taskgraph 7.50, 10.47, 11.27 s), so the median is a throttled frame and the first-frame ratio is 1.03. First-frame ratios for the rest: chain 30 1.00, chain 100 0.94, wide 0.80, comp 0.93. Task graph tiny chain 1000 is slower than legacy in every frame (0.38-0.41 s against 0.32-0.33 s) and its warm frame too (0.406 against 0.343 s).

Against After admission fix (Task graph, what the thread budget changed): chain 30 HD 1.1217 -> 1.0125 s (ratio 1.07 -> 0.97); chain 100 HD 3.4686 -> 3.0829 s (1.15 -> 0.92); wide 100 HD 1.6945 -> 1.5406 s (0.87 -> 0.79, parallelism 3.30 -> 3.57); comp 100 HD 4.1545 -> 3.6881 s (1.05 -> 0.93, parallelism 2.66 -> 3.23); mixed 100 HD 11.7099 -> 10.4686 s (1.18 -> 0.95, ratio of the range 1.06 -> 1.00); range per-frame ratios chain 30 1.09 -> 0.97, chain 100 1.07 -> 0.96, wide 0.98 -> 0.91, comp 1.02 -> 0.97; tiny chain 1000 0.3332 -> 0.3980 s (1.02 -> 1.22, worse); tiny wide 1000 0.4526 -> 0.4952 s (0.71 -> 0.78, worse); tiny comp 300 0.2156 -> 0.2087 s (0.86 -> 0.82). Legacy did not move (comp 3.9560 -> 3.9715 s). The HD Task graph rows all gained 8-12% (the per-task thread budget keeps lone tasks on the whole pool); the tiny chain and wide rows lost 9-19%, so per-task budget bookkeeping costs on 1000-task serial graphs.

### Legacy against After M62

Median frame of Legacy now against After M62 (`settings=''`; After M62 had no cooldown, so the HD ratios mostly measure that):

| config | After M62 s | legacy now s | ratio |
|---|---|---|---|
| chain 30 hd | 1.2958 | 1.0460 | 0.81 |
| chain 100 hd | 5.3744 | 3.3652 | 0.63 |
| wide 100 hd | 3.2296 | 1.9467 | 0.60 |
| comp 100 hd | 6.6549 | 3.9715 | 0.60 |
| mixed 100 hd | 12.2405 | 10.9741 | 0.90 |
| chain 1000 tiny | 0.3203 | 0.3254 | 1.02 |
| wide 1000 tiny | 0.6497 | 0.6354 | 0.98 |
| comp 300 tiny | 0.2676 | 0.2535 | 0.95 |

### Occupancy

`SAMPLER=states`, HD, 6 timed frames plus the warm frame (chain 30 also an 8-frame range), 120 samples requested at 0.5 s; the runs end earlier, so sample counts are 17-73 and the 1-thread samples include the build tail and exit. D-state threads were not counted. Mean includes the 1-thread samples.

| run | samples | 1 | 2 | 3 | 4 | 5+ | mean running | share at 4 | cpu_khz_mean MHz | frame s |
|---|---|---|---|---|---|---|---|---|---|---|
| legacy comp 100 | 73 | 24 | 10 | 7 | 32 | 0 | 2.64 | 43.8% | 2200 | 4.62 5.25 7.41 6.53 6.16 6.25 |
| taskgraph comp 100 | 61 | 10 | 8 | 4 | 38 | 1 | 3.20 (3.197) | 63.9% | 2175 | 3.75 3.78 4.08 6.19 5.98 6.44 |
| legacy wide 100 | 22 | 13 | 1 | 0 | 8 | 0 | 2.14 | 36.4% | 2630 | 1.99 1.97 1.96 1.94 1.95 1.93 |
| taskgraph wide 100 | 17 | 2 | 1 | 0 | 14 | 0 | 3.53 | 82.4% | 2586 | 1.67 1.60 1.63 1.67 1.64 1.62 |
| legacy chain 30 range 8 | 23 | 7 | 1 | 1 | 14 | 0 | 2.96 | 60.9% | 2590 | 0.98 1.09 1.12 1.07 1.28 1.04 |
| taskgraph chain 30 range 8 | 22 | 5 | 0 | 4 | 13 | 0 | 3.14 | 59.1% | 2624 | 0.98 1.08 1.01 1.04 1.00 1.10 |

Against After admission fix: Task graph comp mean 2.62 -> 3.20 and share at 4 from 4.5% to 63.9% (the 44-of-66 samples stuck at exactly 3 are now 4 of 61); wide 3.38 -> 3.53 (62.5% -> 82.4%); chain 30 Task graph went from below legacy (After M63: 2.95 against 3.73) to above (3.14 against 2.96). The wide runs are 11-12 s long with 17-22 samples, so the legacy wide mean is dominated by build and exit samples. The comp runs exceed the ~12 s throttling window (frames 4-6 take about 6 s against 3.8-4.1 s).

### Pool-size sweep (Task graph, HD, 3 timed frames, no range, no stats pass)

The P=4 rows were rerun without range and stats (`m63final-sweep4`), so the clock state matches the P=8/16 rows. Median frame is the middle of three; the third comp frame at P=4 and P=8 is a throttling outlier (6.91 s and 6.95 s), so the first frame is listed too.

| P | comp frames s | comp median | comp rss_peak MB | comp khz_mean MHz | wide frames s | wide median | wide rss_peak MB | wide khz_mean MHz |
|---|---|---|---|---|---|---|---|---|
| 4 (default) | 3.77 4.32 6.91 | 4.3159 | 1688 | 2338 | 1.55 1.63 1.62 | 1.6248 | 981 | 2491 |
| 8 | 3.96 6.34 6.95 | 6.3439 | 1776 | 2197 | 1.67 1.72 1.63 | 1.6701 | 1447 | 2522 |
| 16 | 3.89 4.16 5.15 | 4.1597 | 2369 | 2521 | 1.58 1.66 1.70 | 1.6604 | 2076 | 2428 |

FLAG: comp `cpu_khz_mean` at P=8 (2197) is 14.7% below P=16 (2521) and 6% below P=4; the comp frames throttle in the second and third frame in all three runs, so comp medians here are throttle-dominated and only the first frame (3.77 / 3.96 / 3.89 s) is comparable. Wide is flat in P (first frames 1.55 / 1.67 / 1.58 s) and its clocks agree within 4%. Larger pools do not help any more because the per-task budget already puts the whole pool behind a lone task. The P=4 wide RSS (981 MB) is lower than the 1257 MB of the matrix row, which also ran the range and stats.

### Stack profile (Task graph, HD comp 100, 6 timed frames, 60 eu-stack samples)

`samples-m63final-tg-comp100.txt`; load before 0.46, `cpu_khz_mean` 2144 MHz. 48 samples, 22.9 threads per sample. Split of 1097 thread-samples: idle 82.5% (905), busy 11.7% (128), blocked inside a render 5.3% (58; 46 writer in `FrameFuture::wait`, 11 `parallelForOnGlobalPool`, 1 `renderAction`), unknown 0.5%. Mean busy threads per sample 2.67 (eu-stack stops the process, so this is understated). Busy activity: plugin other 52.3%, plugin render 37.5%, engine image alloc/fill 7.8%, libc alloc/copy 2.3%.

Top busy self time: unresolved `[Misc.ofx]` 35.2%; `ofxsMaskMixPix<float,4,1,true>` (Misc.ofx) 14.8%; `ofxsFilterInterpolate2D<float,4,...>` 10.9%; `CImg::_cimg_recursive_apply` (vanvliet blur) 7.8%; `void [Misc.ofx]` 4.7%; a `std::_Function_handler` in NatronRenderer 4.7%; `PixelCopierUnPremult` 3.1%; `Transform3x3Processor` 2.3%; `Natron::Image::checkForNaNsAndFix` 2.3%. Inclusive: `PoolParallelForDetail::drain` 81.2%, `ImageProcessor::multiThreadFunction` 72.7%, `RenderScheduler::runOneTask` 43.8%, `OfxHost::multiThread` 28.1%, `gomp_thread_start` 4.7%. Against After admission fix: `checkForNaNsAndFix` fell 4.5% -> 2.3% and engine alloc/fill 9.7% -> 7.8%; the busy set is now almost entirely pool threads running plugin code (OpenMP 4.5% -> 4.7%, unchanged).

### Gate checks

- FAIL (marginal): comp 100 HD Task graph mean running threads >= 3.2. 3.197 (rounds to 3.20; 38 of 61 samples at 4, up from 3 at 4.5%).
- PASS: wide 100 HD Task graph mean running threads >= 3.2. 3.53 (17 samples).
- FAIL: comp 100 HD single frame Task graph <= 0.8x Legacy. 3.6881 / 3.9715 = x0.93 (first frame x0.93; occupancy run first frame 3.75 / 4.62 = x0.81, but that Legacy frame ran at a lower clock, 2200 vs 2175 MHz, and its frames 2-3 are throttle outliers).
- PASS (borderline): wide 100 HD single frame Task graph <= 0.8x Legacy. 1.5406 / 1.9467 = x0.79 (first frame x0.80; occupancy run 1.67 / 1.99 = x0.84; tiny wide 1000 is x0.78).
- PASS: HD chain 30 <= 1.1x. 1.0125 / 1.0460 = x0.97. PASS: HD chain 100 <= 1.1x. 3.0829 / 3.3652 = x0.92.
- FAIL: tiny chain 1000 <= 1.1x. 0.3980 / 0.3254 = x1.22 (clocks within 5.3%, every frame slower; was x1.02 in After admission fix).
- FAIL: chain 30 HD range 8 per-frame wall Task graph <= 0.85x Legacy. 0.864 / 0.890 = x0.97 (was x1.09).
- PASS: mixed 100 HD Task graph <= 1.0x. 10.4686 / 10.9741 = x0.95 (first frame x1.03, range per-frame x1.00; the median is a throttled frame).
- FAIL: peak RSS growth <= ~66 MB per added pool thread. Wide: +466 MB at P=8 (116 MB/thread), +629 MB from 8 to 16 (79 MB/thread), +1095 MB from 4 to 16 (91 MB/thread); comp +88 MB at P=8 (22 MB/thread), +593 MB from 8 to 16 (74 MB/thread), +681 MB from 4 to 16 (57 MB/thread). The P=4 wide base (981 MB) is lower than other wide P=4 measurements (1220-1267 MB), which inflates the wide growth; against 1257 MB wide is +190 MB at P=8 and +819 MB at P=16 (68 MB/thread).
- PASS: Legacy vs After M62, no row slower than 1.15x. Worst 1.02 (chain 1000 tiny).
- FLAG: no pair of counterpart runs differs by more than 10% in `cpu_khz_mean` except the sweep's comp P=8 against P=16 (14.7%).

## Realistic workloads (2026-10-04, 2db83845a)

Machine and harness as in "After admission fix": `build/release` at `2db83845a`, one configuration at a time, default cooldowns (load before each configuration 0.46-0.49), clock logged. Modes: `BENCH_SETTINGS=renderSchedulerMode=0` (Legacy) and `=1` (Task graph, with `BENCH_RENDER_STATS=1`). Every configuration exited 0; the real set took 1910 s.

Plates (`make_plates.py`, `BENCH_PLATES_RES=all BENCH_PLATE_FRAMES=13`, about 55 s): `plate_hd_1..3` 9.4-9.5 MB per frame (122-124 MB per sequence, half RGBA; 1 and 2 ZIP, 3 PIZ), `plate_uhd_1..3` 37.3-37.7 MB per frame (485-490 MB per sequence), `deep_hd` 31.6 MB per frame (410 MB; one sample per pixel, R G B A Z ZBack float, ZIPS, Z 1-100), 2239 MB in all.

Commands (repo root; `<M>` 0 for legacy, 1 for taskgraph):

```
docker exec -e BENCH_PLATES_RES=all -e BENCH_PLATE_FRAMES=13 -e REPO="$PWD" -e OFX_PLUGIN_PATH="$PWD"/build/assets/Plugins natron-dev \
    bash -lc 'cd "$REPO" && xvfb-run --auto-servernum build/release/Renderer/NatronRenderer -b tools/bench/make_plates.py'
BENCH_TIMEOUT=3600 BENCH_SETTINGS=renderSchedulerMode=<M> tools/bench/run_matrix.sh t9-<legacy|taskgraph>-hd hd 3 8 readchain:30 footagecomp:32 deepcomp:8
BENCH_TIMEOUT=3600 BENCH_SETTINGS=renderSchedulerMode=<M> tools/bench/run_matrix.sh t9-<legacy|taskgraph>-uhd uhd 3 0 iobound:8 rambound:192
python3 tools/bench/classify.py build/bench/results-t9-*.jsonl
```

Results: `build/bench/results-t9-*.jsonl`, logs `build/bench/logs/t9-*`, clocks `build/bench/freq-t9-*.txt`.

Frame columns are the median of 3 timed frames; ratio is taskgraph / legacy. IO columns are the timed frames' totals (3 frames). Plate MB/frame is the plate file bytes the graph decodes per frame; output MB/frame is the written EXR (`none` compression).

| topo | n | nodes | legacy frame s | taskgraph frame s | ratio | range/frame s (L / T) | parallelism (L / T) | io_read / io_write MB (L / T) | rchar MB (L / T) | plate MB/frame | output MB/frame | rss_peak MB (L / T) | max concurrent tasks (tasks run) | cpu_khz_mean MHz (L / T) |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| readchain | 30 hd | 31 | 1.1281 | 1.1260 | 1.00 | 0.917 / 0.902 | 3.01 / 3.01 | 5 / 50, 0 / 50 | 28 / 28 | 9.4 | 16.6 | 1248 / 1346 | 1 (32) | 2615 / 2595 |
| footagecomp | 32 hd | 38 | 1.5764 | 1.3040 | 0.83 | 1.655 / 1.296 | 2.76 / 3.27 | 19 / 51, 0 / 51 | 227 / 227 | 75.3 | 16.8 | 4581 / 4758 | 4 (39) | 2388 / 2485 |
| deepcomp | 8 hd | 10 | 2.0270 | 2.1573 | 1.06 | 1.604 / 1.585 | 1.85 / 1.67 | 0 / 50, 0 / 50 | 416 / 416 | 135.6 | 16.6 | 6129 / 4685 | 2 (4) | 2413 / 2550 |
| iobound | 8 uhd | 7 | 1.3458 | 0.9743 | 0.72 | - / - | 2.07 / 2.97 | 35 / 199, 0 / 199 | 451 / 451 | 149.8 | 66.4 | 3074 / 3079 | 4 (8) | 2440 / 2407 |
| rambound | 192 uhd | 191 | 27.0630 | 24.3242 | 0.90 | - / - | 2.92 / 3.65 | 0 / 199, 0 / 199 | 0 / 1 | 0.0 | 66.4 | 1735 / 2439 | 4 (192) | 1973 / 1739 |

Classifier verdicts (`classify.py`, legacy / taskgraph):

| topo | verdict (L / T) | numbers (taskgraph) |
|---|---|---|
| readchain 30 hd | CPU-bound / CPU-bound | parallelism 3.01 of 4; est. 1.83 GB/s moved; file bytes 26 MB/frame = 0.023 GB/s; 36 ms/node |
| footagecomp 32 hd | under-occupied / CPU-bound | parallelism 2.76 / 3.27; est. 2.11 GB/s moved; file bytes 92 MB/frame = 0.071 GB/s; rss 4.8 GB of a 7.9 GB budget |
| deepcomp 8 hd | under-occupied / under-occupied | parallelism 1.85 / 1.67; file bytes 152 MB/frame = 0.071 GB/s; rss 6.1 / 4.7 GB; 216 ms/node |
| iobound 8 uhd | under-occupied / CPU-bound | parallelism 2.07 / 2.97; file bytes 216 MB/frame = 0.22 GB/s (11% of the 2 GB/s disk threshold); block reads 35 MB legacy, 0 taskgraph |
| rambound 192 uhd | CPU-bound / CPU-bound | parallelism 2.92 / 3.65; rss_peak 1.7 / 2.4 GB of 7.9 GB; est. 2.43 GB/s moved; 127 ms/node |

- No family is IO-bound: with the plates in the page cache block reads are 0-35 MB over three frames, and even counted as disk traffic the plate and output bytes reach at most 0.22 GB/s (UHD iobound). Decode cost shows up as CPU (EXR decompression), not as IO wait.
- `rambound` is not RAM-bound: peak RSS is 1.7 GB (legacy) and 2.4 GB (taskgraph), not the 8.5 GB that 64 live UHD leaves would need, because each leaf's image is released once its merge has consumed it. Its rambound clocks differ by 12% (1973 vs 1739 MHz, taskgraph lower), so its x0.90 understates the taskgraph gain.
- Task graph wins where there are independent branches: UHD iobound x0.72 (4 concurrent tasks), footagecomp x0.83, rambound x0.90. readchain (a serial chain) is even at x1.00. deepcomp is x1.06 with 2 concurrent tasks and only 4 tasks run for 10 nodes, so most of the deep chain runs inside a single task.
- Pixel identity: in a 2-frame smoke (`BENCH_KEEP=1`, frames 1-3 of readchain 10, footagecomp 16, iobound 8, deepcomp 8 at HD and iobound 8, rambound 30 at UHD) every legacy and taskgraph EXR is byte-identical except for 2-3 bytes inside the `capDate` header.
- DeepRead does not report itself frame-varying, so within one process every frame of a `####` deep sequence after the first returned the first frame's samples: frame 2 rendered after frame 1 was byte-identical to frame 1 apart from `capDate`, while frame 2 rendered alone differed in 11.5M bytes. Both modes reproduce it. `graph_bench.py` works around it by keyframing each DeepRead's `disableNode`; the reader itself still needs the fix.

## M67 gate (contended) (2026-10-06)

Native Grade versus OFX Grade (`net.sf.openfx.GradePlugin` major 3 versus 2), release build, `tools/bench/native_vs_ofx.sh m67gate 3`: three ABAB rounds, each a tiny chain of 0 and 1000 Grades (5 frames) and an HD chain of 30 and 100 Grades (3 frames). Results: `build/bench/results-m67gate-r<1..3>-{ofx,native}.jsonl`. The host was quiet when the run started (load1 0.33), but 3 of the 24 configurations began at load1 0.54-0.70 (the previous configuration's tail), so the harness labels the run contended and the absolute numbers are not references. The ratios are, since each round is interleaved and the spread across rounds is at most 0.06.

| round | mem | build | tiny | hd | KB/node ofx -> native | HD ms/node ofx -> native |
|---|---|---|---|---|---|---|
| 1 | 0.216 | 0.886 | 0.503 | 1.731 | 634 -> 137 | 29.34 -> 50.79 |
| 2 | 0.216 | 0.884 | 0.511 | 1.672 | 634 -> 137 | 30.18 -> 50.45 |
| 3 | 0.216 | 0.874 | 0.497 | 1.697 | 634 -> 137 | 29.87 -> 50.69 |
| median | 0.216 | 0.884 | 0.503 | 1.697 | 634 -> 137 | 29.87 -> 50.69 |
| spread | 0.000 | 0.012 | 0.014 | 0.059 | | |

Gate: mem <= 0.50 passes (0.216), build <= 1.15 passes (0.884), tiny <= 1.15 passes (0.503), hd <= 1.05 fails (1.697). Verdict NO-GO.

Median frame wall (s), per config: tiny 1000 ofx 0.337 / native 0.170; hd 30 ofx 1.01 / native 1.62; hd 100 ofx 3.12 / native 5.17. RSS before the first frame (MB), tiny 0 / 1000: ofx 112 / 731, native 112 / 246.

### M67 gate (run 2, after the band split) (2026-10-06)

The same comparison and settings as the section above (`tools/bench/native_vs_ofx.sh m67gate2 3`, release build, three ABAB rounds), re-run after native point ops began splitting their render window into row bands on the global pool. Results: `build/bench/results-m67gate2-r<1..3>-{ofx,native}.jsonl`; the harness summary is `build/m67-perf/gate2.log`.

The run was contended, so the ratios are the result and the absolute numbers are not references. 4 of the 12 OFX configurations started at load1 0.54-1.59 (round 2 hd 100 at 1.11, round 2 tiny 1000 at 0.54, round 3 tiny 1000 at 1.59, round 3 hd 30 at 0.55), while every native configuration started quiet (load1 0.15-0.48, cpu `some avg10` at most 0.74%, io at most 0.18%, no memory pressure). The OFX side was therefore the more disturbed one, which can only have flattered the native ratios slightly; the spread across rounds is at most 0.037.

| round | mem | build | tiny | hd | KB/node ofx -> native | HD ms/node ofx -> native |
|---|---|---|---|---|---|---|
| 1 | 0.216 | 0.871 | 0.498 | 0.700 | 634 -> 137 | 29.99 -> 20.98 |
| 2 | 0.216 | 0.857 | 0.493 | 0.715 | 634 -> 137 | 30.29 -> 21.66 |
| 3 | 0.216 | 0.894 | 0.502 | 0.700 | 634 -> 137 | 29.91 -> 20.95 |
| median | 0.216 | 0.871 | 0.498 | 0.700 | 634 -> 137 | 29.99 -> 20.98 |
| spread | 0.000 | 0.037 | 0.009 | 0.015 | | |

Gate: mem <= 0.50 passes (0.216), build <= 1.15 passes (0.871), tiny <= 1.15 passes (0.498), hd <= 1.05 passes (0.700). Verdict GO, with HD 0.700 (run 1: 1.697).

Cause of run 1's 1.70x: the native point ops ran single-threaded (parallelism 1.0 against the OFX Grade's 3.0), because the host never splits a single render window across threads. They now split their window into row bands on the global pool, within the host's thread budget.

Median frame wall (s), per config: tiny 1000 ofx 0.334 / native 0.167; hd 30 ofx 1.006 / native 0.725; hd 100 ofx 3.105 / native 2.198. RSS before the first frame (MB), tiny 0 / 1000: ofx 112 / 731, native 112 / 246.

## After M67 (ratios only) (2026-10-07, review fixes on `7d1db14cb` against `ce575b4d2`)

Head is the M67 branch after the first review round: `7d1db14cb` plus the review fixes, not yet committed when measured (`build/wt/m64/build/release`). Base, plug-ins, `BENCH_IMPL` and the base/head interleaving are as in the pre-review run below. Three invocations, all from `build/m67-b13/`:

- `bench.sh`: 2 rounds of base then head, each running
  ```
  tools/bench/run_matrix.sh m67b13-r<r>-<base|head>-tiny tiny 5 0 chain:0,1000
  tools/bench/run_matrix.sh m67b13-r<r>-<base|head>-hd hd 3 0 chain:30,100 mixed:100 wide:100 comp:100
  tools/bench/run_matrix.sh m67b13-r<r>-<base|head>-real hd 3 0 readchain:30 footagecomp:32
  tools/bench/run_matrix.sh m67b13-r<r>-<base|head>-node hd 3 0 ccchain:10,40 blurchain:10,40 xfchain:10,40 mergechain:10,40 mergesrcchain:10,40
  ```
- `bench2.sh` (tag `m67b13b`): the same without the tiny set and with only `blurchain` in the node set, after the Blur kernel fix described below. Only Blur changed between the two head builds, so the Grade-only measures (mem, hd, tiny, build) come from `bench.sh`, and everything with a Blur in it comes from `bench2.sh`.
- `bench3.sh`: one more base/head pair of wide 100 and comp 100, because both base configurations of `bench2.sh` round 2 started at load1 7.0–8.8.

The per-node chains (`ccchain`, `blurchain`, `xfchain`, `mergechain`, `mergesrcchain`) are new in `graph_bench.py`; see the README. A node's cost is the marginal frame time between 10 and 40 of them. Transform is `xfchain` minus `chain`, since Transforms in series concatenate, and CheckerBoard is `mergesrcchain` minus `mergechain`.

Host: an external load the sandbox cannot see came and went during the runs (load1 7–9, cpu `some avg10` 50–57%). Configurations started under it were discarded: head footagecomp and both head `xfchain` sizes in round 1, base `mergechain` 40 and `mergesrcchain` 10 in round 1, and base wide and comp in `bench2.sh` round 2. Of the rest, a few started at load1 0.50–1.0 with cpu pressure under 2.3%, the previous configuration's tail. All configurations exited 0. `build/m67-b13/analyze.py <tag>` writes `build/bench/results-<tag>-combined.jsonl` and prints the ratios.

### Ratios (head / base)

| measure | pre-review (median) | r1 | r2 | median |
|---|---|---|---|---|
| mem: idle RSS per node, (chain 1000 − chain 0) tiny | 0.198 | 0.195 | 0.198 | **0.197** |
| hd: HD marginal per Grade, (chain 100 − chain 30) / 70 | 0.708 | 0.729 | 0.739 | **0.734** |
| build: chain 1000 tiny build_s | 0.878 | 0.900 | 0.900 | 0.900 |
| tiny chain 1000 frame | 0.507 | 0.545 | 0.521 | 0.533 |
| HD readchain 30 frame | 0.742 | 0.742 | 0.691 | 0.716 |
| HD comp 100 frame | 1.027 | 0.841 | 0.825 (r3) | **0.833** |
| HD mixed 100 frame | 1.102 | 0.766 | 0.743 | **0.755** |
| HD wide 100 frame | 1.194 | 0.904 | 0.917 (r3) | **0.911** |
| HD footagecomp 32 frame | 1.199 | 0.946 | 0.934 | **0.940** |

The mem, hd, build and tiny rows are from `bench.sh`, the others from `bench2.sh` (wide and comp round 2 from `bench3.sh`). In `bench.sh`, before the Blur fix, the same graphs gave mixed 0.908/0.855, wide 0.902/0.885, comp 0.917/0.935 and footagecomp 1.158 (its quiet round).

Per node at HD (marginal wall ms/node, base → head, quiet rounds; CPU ms/node from the median `frame_cpu_s`):

| node | wall ms/node | wall ratio | CPU ms/node | CPU ratio |
|---|---|---|---|---|
| Grade (`chain`) | 30.5 → 22.4 | 0.73 | 98 → 71 | 0.73 |
| ColorCorrect (`ccchain`) | 62.5 → 45.3 | 0.72 | 218 → 154 | 0.71 |
| Blur, size 3 (`blurchain`) | 108.3 → 90.6 | 0.84 | 272 → 298 | 1.10 |
| Blur before the kernel fix | 107.6 → 109.0 | 1.01 | 274 → 366 | 1.34 |
| Transform (`xfchain` − `chain`) | 53.1 → 43.3 | 0.82 | 173 → 145 | 0.84 |
| Merge (`mergechain`, round 2) | 19.3 → 20.1 | 1.04 | 53 → 60 | 1.13 |
| Merge + CheckerBoard (`mergesrcchain`, round 2) | 23.6 → 22.1 | 0.94 | 74 → 70 | 0.96 |

The Merge and CheckerBoard costs are small, about 20 ms/node, so their ratios are within a few ms of noise. CheckerBoard alone, by subtraction, is about 4 → 2 ms/node.

rss_peak (MB, median, base → head): mixed 100 951 → 630, wide 100 923 → 859, comp 100 1685 → 1465, footagecomp 32 2035 → 2039.

### Gate checks

- PASS: mem is within 0.1 of the P1.T6 gate median. 0.197 against 0.216.
- PASS: hd is within 0.1 of the gate median. 0.734 against 0.700 (+0.034).
- PASS: HD mixed (0.755), wide (0.911) and footagecomp (0.940) are at or below 1.0x base. comp 100 is at 0.833.

### What closed the gap

- **Merge and CheckerBoard** (operators resolved to per-operator row functions once per render, fewer row copies, CheckerBoard filled in runs) brought wide 100 from 1.19 to about 0.90 with no other change to that graph.
- **ColorCorrect** (identity groups skipped, curves through `CurveSnapshot`) is at 0.71 of OFX per node.
- **Transform** (affine fast path in the resampler) is at 0.82 per node.
- **Blur** was the rest. In `bench.sh` footagecomp stayed at 1.16 in its quiet round. Ablations of footagecomp (OFX and native, 2 rounds each) put the whole excess on its Blurs: without them head ran at 0.93–0.94, while the static-transform and unmasked variants stayed at 1.03–1.10. An eu-stack profile showed 72% of the busy Blur samples in `BlurKernels::LineFilter::applyVanVliet`. In `blurchain` native Blur used 1.34x CImg's CPU per node, and only matched it in wall time through higher parallelism (3.3 against 2.5); in footagecomp the branches compete for cores, so the CPU cost showed. A standalone benchmark of the kernel on an HD RGBA frame took 236 ms at `-O2` (how Natron's release build compiles it) and 129 ms at `-O3`; CImg's own recursion took 137 ms at openfx-misc's `-Ofast` and 234 ms at `-O2`. At `-O2` GCC keeps the three-term `val[]` loops as loops, so the recurrence state stays in memory. `#pragma GCC unroll 4` on those loops gives 133 ms at `-O2`, with output bit-identical to the old code at `-O0` and `-O2` across all orders, both boundaries, five sigmas and strided lines, and Blur parity in the release build still at a max diff of 0.

## After M67, pre-review run (contended, ratios only) (2026-10-07, `31fc0fbbe` against `ce575b4d2`)

Head is the M67 tip `31fc0fbbe` (`build/wt/m64/build/release`, `build/assets/Plugins`): 34 core IDs are native, and their OFX plugins are retired. Base is the M63 tip `ce575b4d2` (`build/wt/m67-base/build/release`, with the bundle at pin `3060fe33` kept as `build/assets/Plugins.pre-m67`), where the same IDs are OFX. Base runs with `BENCH_IMPL=ofx` (Grade major 2) and head with `BENCH_IMPL=native` (Grade major 3). Every other ID is unversioned, so it resolves to OFX on base and native on head. Both run the head's `graph_bench.py`. The two builds alternate in one invocation (`build/m67-b12/bench.sh`), base then head, for 2 rounds, with the harness defaults (load1 < 0.5 then 60 s before each configuration). Each round runs:

```
tools/bench/run_matrix.sh m67vs-r<r>-<base|head>-tiny tiny 5 0 chain:0,1000 wide:1000 comp:300
tools/bench/run_matrix.sh m67vs-r<r>-<base|head>-hd hd 3 0 chain:30,100 mixed:100 wide:100 comp:100
tools/bench/run_matrix.sh m67vs-r<r>-<base|head>-real hd 3 0 readchain:30 footagecomp:32
```

Base used `BENCH_RENDERER_DIR`/`BENCH_PLUGIN_PATH`. Both used `BENCH_PLATES_DIR` set to the main checkout's `build/bench/fixtures` and `BENCH_TIMEOUT=3600`. All 44 configurations exited 0, and the whole run took 79 minutes. `build/m67-b12/analyze.py` tags each record with `build` (base or head) and writes `build/bench/results-m67vs-combined.jsonl`, which `compare.py --pair-field build base head` reads twice.

Host: 38 of 44 configurations started quiet. Six started at load1 0.50–0.72, the previous configuration's tail:
- head round 1: mixed 100 hd, readchain 30, chain 1000 tiny, wide 1000 tiny;
- head round 2: mixed 100 hd, wide 100 hd.

The cpu, io and memory `some avg10` stayed at or below 1.61% at every start, and memory pressure was 0 throughout. So the run is contended and these ratios are the result, not absolute references. Every configuration that feeds the per-node HD cost (chain 30 and 100 hd, both builds, both rounds) and all of round 2's tiny chain started quiet. Mean clocks per pair are within 10% (no `compare.py` clock note).

### Ratios (head / base, median of the 2 rounds)

| measure | r1 | r2 | median | P1.T6 gate median |
|---|---|---|---|---|
| mem: idle RSS per node, (chain 1000 − chain 0) tiny | 0.198 | 0.198 | **0.198** | 0.216 |
| hd: HD marginal per node, (chain 100 − chain 30) / 70 | 0.709 | 0.707 | **0.708** | 0.700 |
| build: chain 1000 tiny build_s | 0.872 | 0.884 | 0.878 | 0.871 |
| tiny chain 1000 frame | 0.513 | 0.500 | 0.507 | 0.498 |
| tiny wide 1000 frame | 0.351 | 0.323 | 0.337 | |
| tiny comp 300 frame | 0.718 | 0.721 | 0.719 | |
| HD readchain 30 frame | 0.730 | 0.753 | 0.742 | |
| HD comp 100 frame | 1.023 | 1.030 | 1.027 | |
| HD mixed 100 frame | 1.099 | 1.105 | **1.102** | |
| HD wide 100 frame | 1.183 | 1.205 | **1.194** | |
| HD footagecomp 32 frame | 1.220 | 1.178 | **1.199** | |

The largest spread across rounds is 0.042 (footagecomp).

Per node (indicative, from the quiet configurations): idle RSS is 625 KB/node on base and 124 KB/node on head. HD marginal cost is 30.0 ms/node (OFX Grade) and 21.3 ms/node (native Grade).

rss_peak (MB, median, base → head):

| config | base → head | ratio |
|---|---|---|
| chain 1000 tiny | 759 → 264 | 0.35 |
| wide 1000 tiny | 1213 → 378 | 0.31 |
| comp 300 tiny | 410 → 198 | 0.48 |
| chain 30 hd | 506 → 507 | 1.00 |
| chain 100 hd | 629 → 471 | 0.75 |
| mixed 100 hd | 924 → 691 | 0.75 |
| wide 100 hd | 926 → 890 | 0.96 |
| comp 100 hd | 1659 → 1515 | 0.91 |
| readchain 30 hd | 694 → 604 | 0.87 |
| footagecomp 32 hd | 2008 → 2008 | 1.00 |

`compare.py --pair-field build base head results-m67vs-combined.jsonl results-m67vs-combined.jsonl` (default threshold 1.5, nothing flagged, exit 0):

```
chain n=0 res=tiny named=True      build_s 0.0046->0.0025 x0.54  frame_s 0.0015->0.00145 x0.97  parallelism 1.12->1.09 x0.97  rss_mb 120.5->118 x0.98  io_r 0MB->0MB x-  io_w 0.06144MB->0.06144MB x1.00  load1 0.2->0.335  psi_cpu 0.345->0.48  psi_io 0.07->0.235  khz_mean 1.888e+06->1.754e+06
chain n=30 res=hd named=True       build_s 0.09525->0.0505 x0.53  frame_s 0.9802->0.74 x0.76  parallelism 3.15->3 x0.95  rss_mb 131->109 x0.83  io_r 0MB->0MB x-  io_w 49.83MB->49.83MB x1.00  load1 0.215->0.075  psi_cpu 0.295->0.32  psi_io 0.115->0  khz_mean 2.341e+06->2.304e+06
chain n=100 res=hd named=True      build_s 0.3105->0.1889 x0.61  frame_s 3.082->2.228 x0.72  parallelism 3.235->3.13 x0.97  rss_mb 174->119 x0.68  io_r 0MB->0MB x-  io_w 49.83MB->49.83MB x1.00  load1 0.31->0.28  psi_cpu 0.24->0.49  psi_io 0.03->0  khz_mean 2.617e+06->2.512e+06
chain n=1000 res=tiny named=True   build_s 6.646->5.834 x0.88  frame_s 0.3333->0.1689 x0.51  parallelism 1.01->1.02 x1.01  rss_mb 731->239 x0.33  io_r 0MB->0MB x-  io_w 0.06144MB->0.06144MB x1.00  load1 0.325->0.39  psi_cpu 0.275->0.21  psi_io 0.025->0.095  khz_mean 2.521e+06->2.522e+06
comp n=100 res=hd named=True       build_s 0.3846->0.2094 x0.54  frame_s 3.729->3.828 x1.03  parallelism 3.165->3.365 x1.06  rss_mb 196->122 x0.62  io_r 0MB->0MB x-  io_w 53.9MB->53.9MB x1.00  load1 0.37->0.27  psi_cpu 0.425->0.295  psi_io 0->0  khz_mean 2.574e+06->2.613e+06
comp n=300 res=tiny named=True     build_s 1.325->0.7937 x0.60  frame_s 0.2132->0.1533 x0.72  parallelism 1.575->1.395 x0.89  rss_mb 360->156 x0.43  io_r 0MB->0MB x-  io_w 1.29MB->1.29MB x1.00  load1 0.285->0.18  psi_cpu 0.41->0.33  psi_io 0->0  khz_mean 2.08e+06->1.997e+06
footagecomp n=32 res=hd named=True build_s 0.5184->0.4143 x0.80  frame_s 1.31->1.571 x1.20  parallelism 3.32->3.325 x1.00  rss_mb 169.5->135.5 x0.80  io_r 28.37MB->0MB x0.00  io_w 50.55MB->50.55MB x1.00  load1 0.195->0.315  psi_cpu 0.315->0.565  psi_io 0.805->0.05  khz_mean 2.397e+06->2.458e+06
mixed n=100 res=hd named=True      build_s 0.3743->0.2117 x0.57  frame_s 11.31->12.47 x1.10  parallelism 2.925->3.28 x1.12  rss_mb 191->121 x0.63  io_r 0MB->0MB x-  io_w 73.56MB->73.56MB x1.00  load1 0.2->0.56  psi_cpu 0.33->0.46  psi_io 0.12->0  khz_mean 2.261e+06->2.28e+06
readchain n=30 res=hd named=True   build_s 0.1703->0.1268 x0.74  frame_s 1.038->0.7695 x0.74  parallelism 3.06->2.95 x0.96  rss_mb 133->113 x0.85  io_r 14.09MB->0MB x0.00  io_w 49.83MB->49.83MB x1.00  load1 0.29->0.34  psi_cpu 0.445->0.34  psi_io 0->0.76  khz_mean 2.303e+06->2.163e+06
wide n=100 res=hd named=True       build_s 0.4436->0.2162 x0.49  frame_s 1.557->1.859 x1.19  parallelism 3.545->3.58 x1.01  rss_mb 210->125 x0.60  io_r 0MB->0MB x-  io_w 49.83MB->49.83MB x1.00  load1 0.385->0.4  psi_cpu 0.445->0.29  psi_io 0->0.795  khz_mean 2.455e+06->2.483e+06
wide n=1000 res=tiny named=True    build_s 7.108->4.319 x0.61  frame_s 0.4562->0.1535 x0.34  parallelism 1.455->1.475 x1.01  rss_mb 1111->314 x0.28  io_r 0MB->0MB x-  io_w 0.06144MB->0.06144MB x1.00  load1 0.3->0.52  psi_cpu 0.275->0.25  psi_io 0->0  khz_mean 2.545e+06->2.404e+06
```

### Gate checks

- PASS: mem is no worse than the P1.T6 gate median plus 0.1. 0.198 against 0.216; it is better.
- PASS: hd is no worse than the P1.T6 gate median plus 0.1. 0.708 against 0.700 (+0.008).
- Every configuration exited 0.

### Finding: the HD graphs that mix in non-Grade nodes got slower

Native Grade is faster at every size: chain 30 and 100 HD run at 0.72–0.76, readchain at 0.74, and tiny chain at 0.51. All tiny graphs run at 0.34–0.72 and all build times at 0.49–0.88. Idle RSS falls to 0.20 per node and peak RSS to 0.31–0.48 on the tiny graphs.

Three HD graphs regressed, all reproducing in both rounds within 0.04:
- mixed 100 at 1.10;
- wide 100 at 1.19;
- footagecomp 32 at 1.20.

comp 100 is at 1.03. Parallelism is unchanged or higher in every one, so the extra time is CPU work, not lost occupancy. The median CPU-seconds per frame rise from 5.56 to 6.63 (wide), 32.9 to 40.8 (mixed) and 4.34 to 5.12 (footagecomp).

Subtracting the Grades' share gives an estimate of where it goes. From chain 100, a Grade costs 0.100 s on OFX and 0.070 s on native, in CPU-seconds per frame per node. On that basis:
- wide's non-Grade nodes (33 CheckerBoard, 32 Merge and the writer) go from about 2.3 to 4.3 CPU-s, roughly 1.9x;
- mixed's Blur, Transform and ColorCorrect (25 each) go from about 30.4 to 39.1 CPU-s, roughly 1.3x.

This is an estimate by subtraction, not a profile. The next step is per-node HD chains of Merge, CheckerBoard, Blur, Transform and ColorCorrect alone (OFX on base, native on head), plus an eu-stack profile of the slowest. Only Grade is in `NATIVE_MAJORS` and has been chained on its own so far.

### Input for M64

At HD on this host, a native Grade costs 21.3 ms/node against 30.0 ms/node for the OFX Grade. The `stream_bench` bandwidth floor for one node-at-a-time pass is about 5 ms/node (5.1 ms at 12.9 GB/s in the M64 scout). So one full-frame memory pass is now about 24% of a native Grade node, up from about 17% of an OFX Grade.

M64's kill-gate premise is that plugin compute dwarfs the memory pass, so strip pulling can't reach 1.3x on Grade chains. That premise is weaker but still holds on this host. Suppose tiling or fusing removed the whole bandwidth cost down to the scout's fused 1.15 ms/node. A chain of native Grades would then gain at most about 21.3 / (21.3 − 5.1 + 1.15) ≈ 1.23x, still under the 1.3x gate, unless the per-node compute or the per-image engine passes (alloc/fill, `checkForNaNsAndFix`) also shrink.

The native point ops are fusion-ready (`PixelKernel`), so M64 can fuse the kernels as well as tile. That removes the per-node fork-join and the intermediate images, which strip pulling alone cannot do. M64's estimate should be redone with fusion of native kernels as the mechanism, not OFX strip pulls.

This is one data point from a 4-core N100. On a many-core workstation the per-node compute divides across more cores while memory bandwidth grows far less, so the bandwidth share of a native node, and with it M64's possible gain, is larger there than measured here.

## M137 before (2026-10-19, e349888f0)

Machine: 4-core Intel N100, 15 GB RAM. Build: remote stripped release AppImage of `e349888f0` (engine identical to `main` d521f111a), extracted to `build/m137-before/squashfs-root`; `build/release/Renderer/NatronRenderer` and `build/assets/Plugins` are symlinks to its `bin/NatronRenderer` and `Plugins/OFX/Natron`. Run in the `natron-dev` container, nothing else running; three rounds, each a fresh process. Host load average at the start of the graph runs was 2.8 to 5.6, so absolute values are noisy; compare ratios.

Commands (repo root, per round; `node_profile.sh` arg `8` is the chain length, threads are all 4 cores):

```
tools/bench/node_profile.sh cpu 8 grade blur transform dissolve
tools/ci/local/devshell.sh bash -lc "cd $PWD && BENCH_TOPO=<topo> BENCH_N=50 BENCH_RES=uhd BENCH_OUT=build/bench/m137-before.jsonl xvfb-run -a build/release/Renderer/NatronRenderer -b tools/bench/graph_bench.py"
```

`<topo>` is blurchain, xfchain or ccchain. Per-node figure: the `cpuN/Mpx` statistic of `node_profile_summary.py` (pixel-weighted median task wall time, ms per megapixel, UHD, chain of 8, steady frames) via `cpu_ms_per_mpx`. Raw records are in `build/bench/m137-before-r<round>/` and `build/bench/m137-before.jsonl`.

| node | r1 | r2 | r3 | median | spread (max-min)/median |
|---|---|---|---|---|---|
| grade (ms/Mpx) | 9.68 | 13.99 | 14.32 | 13.99 | 33% |
| blur (ms/Mpx) | 36.80 | 40.23 | 57.05 | 40.23 | 50% |
| transform (ms/Mpx) | 13.93 | 14.45 | 17.72 | 14.45 | 26% |
| dissolve (ms/Mpx) | 11.01 | 10.44 | 12.49 | 11.01 | 19% |

Graph benchmarks, N=50, uhd, 3 timed frames after a warm-up; round value is the median frame wall time (s):

| topo | r1 | r2 | r3 | median | spread | parallelism | peak RSS (MB) |
|---|---|---|---|---|---|---|---|
| blurchain | 12.30 | 12.36 | 12.84 | 12.36 | 4% | 3.2 | 642 |
| xfchain | 34.14 | 19.89 | 20.31 | 20.31 | 71% (r1 outlier; r2/r3 within 2%) | 3.4 | 4480 |
| ccchain | 14.79 | 14.02 | 14.69 | 14.69 | 5% | 3.4 | 550 |

xfchain r1's frames were 40.9, 34.1 and 20.2 s, so it was still settling; r2 and r3 are the steady figure.

### M137 after (2026-10-20, 862c37f11 + golden commit 6f3cb3e27) against before (e349888f0)

Machine: 4-core Intel N100 (`model name: Intel(R) N100`, 4 cores), 15 GB RAM, `natron-dev` container. Host load average at the start (first before run, 06:23): 22.9 20.5 16.4. The host was not quiet: nothing in the container was running, but `vmstat` showed 15 to 46 blocked processes and 68% iowait from outside the container (swap in use, about 200 MB free), and load at the start of each side ranged 4.6 to 27.3 (see `build/bench/m137-p10/binaries.log`). Only round 3 ran on a mostly settled host (graph parallelism 3.4 to 3.6 against 1.9 to 2.4 in rounds 1 and 2). Compare ratios, and weigh the round 3 row.

Builds: before is the remote release AppImage of `e349888f0`, after is the remote release AppImage of this branch (`build/remote/release/Natron-2.6.0-x86_64.AppImage`, built from `862c37f11` plus the golden commit `6f3cb3e27`), extracted to `build/m137-before/squashfs-root` and `build/m137-after/squashfs-root`. Each side was selected by repointing the `build/release/Renderer/NatronRenderer` and `build/assets/Plugins` symlinks before its runs; the path and the sha256 of `bin/NatronRenderer.bin` (before `dc76ecbb...`, after `be9ffc26...`) are logged per round in `binaries.log`. Three rounds, each round the before build then the after build, same commands as above (`node_profile.sh cpu 8 grade blur transform dissolve`, then `BENCH_TOPO=blurchain|xfchain|ccchain BENCH_N=50 BENCH_RES=uhd` with `BENCH_OUT=build/bench/m137-p10/graph-<side>.jsonl`). Raw outputs are in `build/bench/m137-p10/` (`before-r<round>/`, `after-r<round>/`, `graph-before.jsonl`, `graph-after.jsonl`, logs).

Gate: after-median within the pair's spread (the larger of the two sides' spreads) or within 3%, whichever is larger. Every case passes that gate, but only because the spreads are 23% to 58%, so the gate cannot see a regression smaller than the host noise. The per-round deltas below are the more informative reading.

| case | before r1 / r2 / r3 | after r1 / r2 / r3 | before median | after median | delta | before spread | after spread | gate |
|---|---|---|---|---|---|---|---|---|
| grade (ms/Mpx) | 12.20 / 23.84 / 23.02 | 24.40 / 24.31 / 13.08 | 23.02 | 24.31 | +5.6% | 51% | 47% | pass |
| blur (ms/Mpx) | 58.07 / 50.86 / 66.83 | 50.33 / 58.91 / 34.35 | 58.07 | 50.33 | -13.3% | 28% | 49% | pass |
| transform (ms/Mpx) | 29.96 / 28.16 / 23.42 | 43.04 / 42.59 / 19.32 | 28.16 | 42.59 | +51.2% | 23% | 56% | pass |
| dissolve (ms/Mpx) | 18.05 / 19.83 / 10.21 | 21.98 / 23.87 / 13.40 | 18.05 | 21.98 | +21.8% | 53% | 48% | pass |
| blurchain (s/frame) | 19.20 / 19.58 / 11.90 | 19.34 / 20.86 / 11.93 | 19.20 | 19.34 | +0.7% | 40% | 46% | pass |
| xfchain (s/frame) | 37.57 / 37.48 / 19.36 | 42.72 / 46.02 / 21.16 | 37.48 | 42.72 | +14.0% | 49% | 58% | pass |
| ccchain (s/frame) | 22.11 / 22.52 / 13.84 | 23.44 / 22.61 / 14.65 | 22.11 | 22.61 | +2.2% | 39% | 39% | pass |

Per-case deltas by round (after against the before run of the same round):

| case | r1 | r2 | r3 |
|---|---|---|---|
| grade | +100% | +2% | -43% |
| blur | -13% | +16% | -49% |
| transform | +44% | +51% | -18% |
| dissolve | +22% | +20% | +31% |
| blurchain | +1% | +7% | +0.3% |
| xfchain | +14% | +23% | +9% |
| ccchain | +6% | +0.4% | +6% |

Graph rows are the median of 3 timed frames per round. In round 3 the three frames of a run agree within 2% on both sides (blurchain 11.85 to 11.93 s before, 11.83 to 12.00 s after; xfchain 19.13 to 19.46 s before, 21.16 to 21.26 s after; ccchain 13.75 to 13.85 s before, 14.64 to 14.79 s after), so the round 3 graph deltas (+0.3%, +9.3%, +5.8%) are not frame noise. Peak RSS and parallelism are unchanged between the sides (xfchain 4.4 to 4.5 GB, blurchain about 600 MB, ccchain about 550 MB).

### M137 after, single render thread (2026-10-20), against before (e349888f0)

The run above could not resolve regressions under the host noise, so the per-node cases were re-measured on a quiet host (load 0.2 to 1.2) with one render thread (`--setting renderThreads=1`; `-1` segfaults on both builds), each side's own `squashfs-root` binary and `Plugins`, `NATRON_GPU=off`, `node_profile.py` with a chain of 4, UHD float, 8 frames plus the re-render. Six rounds, before/after order alternating each round (ABBA). The statistic is the minimum ms/Mpx per side, since later frames in a process drift slower; per-round minima agree within about 1%. Raw data in `build/bench/m137-perf/serial/` (862c37f11) and `build/bench/m137-perf/fix1/` (8c5a37d90).

| node | before min | after min, 862c37f11 | delta | after min, 8c5a37d90 | delta |
|---|---|---|---|---|---|
| dissolve | 14.44 | 19.39 | +34.3% | 7.87 | -45.5% |
| transform | 61.30 | 68.85 | +12.3% | 59.96 | -2.3% |
| colorcorrect | 54.85 | 57.79 | +5.4% | 50.35 | -8.1% |
| grade | 24.07 | 21.78 | -9.5% | 21.14 | -12.1% |
| blur | 48.78 | 48.07 | -1.5% | 47.83 | -0.7% |

The 862c37f11 regressions came from the generic finish pass running when it was a plain copy (no mask, mix 1, no divisor, all channels), an unused row copy and a second read of the base input in Composites, and ColorCorrect's `toneWeight` no longer being inlined. 8c5a37d90 (with 7e4f4858a) removes all three; every native golden is unchanged.

Graph benchmarks at 8c5a37d90, four ABBA rounds (`BENCH_N=50 BENCH_RES=uhd`, default render threads), raw data in `build/bench/m137-g2/`. Host load rose from 1.0 to about 4 after round 1. Values are the median of 3 timed frames per run, in s/frame; the delta column is the median over rounds.

| case | before r1 / r2 / r3 / r4 | after r1 / r2 / r3 / r4 | delta |
|---|---|---|---|
| blurchain | 13.03 / 11.72 / 11.76 / 11.67 | 11.61 / 13.93 / 11.63 / 11.58 | -1.0% |
| xfchain | 23.93 / 18.88 / 18.81 / 18.87 | 18.09 / 22.48 / 18.13 / 17.95 | -4.1% |
| ccchain | 13.53 / 13.55 / 13.59 / 13.41 | 14.45 / 12.69 / 12.67 / 12.63 | -6.3% |

Rounds 3 and 4 are steady within a run (frames within 1%) and agree: blurchain -1% to +0.2%, xfchain -4.7%, ccchain -6.5%. Rounds 1 and 2 each have one side with a 15 to 25% outlier, in both directions.

## Project file I/O: XML `.ntp` against `.ntpz` (2026-10-23)

A one-off comparison taken while both writers existed; the scripts that produced it (`tools/bench/project_io_bench.py`, `tools/bench/make_heavy_project.py`) were then deleted and remain in git history.

Machine: 4-core Intel N100, 15 GB RAM. Release AppImage run natively under `xvfb-run` with NatronRenderer. Heavy project: 200 unfinished 500-point beziers standing in for strokes (the Python roto API can't create paint strokes), 30 feathered beziers × 24 control points × 200 keys, 16 tracks × 2000 frames, plus the `keying_grade` graph. Each run takes the median of 7 timings after a warm-up.

| Run | `.ntpz` save (s) | XML save (s) | Autosave (s) | `.ntpz` load (s) |
|-----|------------------|--------------|--------------|------------------|
| 1   | 7.52             | 16.80        | 7.72         | 16.13            |
| 2   | 7.62             | 17.17        | 7.68         | 15.41            |
| 3   | 19.00            | 17.68        | 7.53         | 20.17            |

Run 3's `.ntpz` save and load were contended by other work on the host; runs 1 and 2 ran on an idle host.

| File | Bytes |
|------|-------|
| XML `.ntp` | 1,202,628,104 |
| `.ntpz` (save and autosave) | 53,661,635 |

`.ntpz` is 22.4× smaller. The median of the three run medians is 7.62 s for the `.ntpz` save against 17.17 s for XML (2.3× faster), and 7.68 s for autosave. XML loading was no longer possible when this was measured, so there is no load comparison.

## Bezier keying before and after incremental GUI copy (2026-10-27)

Machine: 4-core Intel N100, 15 GB RAM, in the natron-dev container. Release AppImages extracted and run with NatronRenderer: "before" is main at 39930fe80 (M122), "after" is M163 at 2bf6ff26a with all three phases. `tools/bench/bezier_keying_bench.py`, auto-keying on.

| build | shapes x points | keys | keying (s) | median edit (ms) | slope |
|---|---|---|---|---|---|
| before | 1 x 24 | 50 / 100 / 200 | 3.56 / 16.82 / 73.51 | 6.796 | 2.18 |
| after | 1 x 24 | 50 / 100 / 200 | 0.038 / 0.101 / 0.202 | 0.020 | 1.20 |
| after (heavy) | 30 x 24 | 200 | 5.83 | 0.018 | — |

At 200 keys keying is about 360 times faster and the per-edit cost no longer grows with the key count. The heavy preset was not run on the before build: at its measured cost it would take about 30 x 73.5 s, roughly 37 minutes.

## 2026-10-28 — M180 - Loop Block Core vs main

Main-branch AppImage against the M180 - Loop Block Core AppImage at 99a0de9d4, both run natively under `xvfb-run` with NatronRenderer in `natron-dev`, driven by `build/bench-m180/driver.sh` (raw data in `build/bench-m180/`, matrix results in `build/bench/results-<tag>.jsonl`, comp wall times in `build/bench-m180/comps.jsonl`). Three batches, order main-first in batches 1 and 3 and m180-first in batch 2; a run was discarded and retried when a foreign Natron process appeared on the host. Matrix configurations: `tiny 5 frames chain:1000`, `tiny 5 frames comp:300`, and `hd 3 frames, range 8` for `chain:30`, `wide:100`, `comp:100`, `mixed:100`. Comps render frames 1-6 of `keying_grade`, `cg_multipass` and `defocus_retime`.

Median, min and max are over batches. Delta is m180 against main on the medians. Spread is the larger of the two variants' (max - min) / median; a delta is marked real only when its magnitude exceeds that spread.

Data gaps. (1) The `footagecomp:32` configuration produced no data in any batch: `make_plates.py` had not been run, so `plate_hd_1.####.exr` was missing and every run exited 3. (2) The retry loop in `driver.sh` runs `shift` inside the per-try loop, so a retried run loses its first argument and writes no results file. Batch 1's five accepted retries (`tiny chain:1000`, `tiny comp:300`, `hd chain:30`, `hd wide:100`, `hd comp:100`) therefore have no matrix data, and those five scenarios rest on batches 2 and 3 only. `hd mixed:100` has all three batches. The comps are unaffected (18 of 18 present).

Median frame wall (s)

| scenario | main median | m180 median | delta | main min–max | m180 min–max | spread | batches | verdict |
|---|---|---|---|---|---|---|---|---|
| mixed-100-hd | 6.76 | 4.045 | -40.2% | 3.859–9.791 | 3.892–7.177 | 88% | 3/3 | noise |
| chain-1000-tiny | 0.213 | 0.2124 | -0.2% | 0.2114–0.2145 | 0.2115–0.2134 | 1% | 2/2 | noise |
| comp-300-tiny | 0.1317 | 0.1337 | +1.5% | 0.1299–0.1336 | 0.13–0.1374 | 6% | 2/2 | noise |
| chain-30-hd | 0.5981 | 0.5792 | -3.2% | 0.5927–0.6036 | 0.577–0.5813 | 2% | 2/2 | real |
| wide-100-hd | 1.427 | 1.513 | +6.0% | 1.308–1.546 | 1.337–1.689 | 23% | 2/2 | noise |
| comp-100-hd | 2.318 | 2.12 | -8.6% | 2.183–2.454 | 2.116–2.123 | 12% | 2/2 | noise |

Range wall, 8 frames (s)

| scenario | main median | m180 median | delta | main min–max | m180 min–max | spread | batches | verdict |
|---|---|---|---|---|---|---|---|---|
| mixed-100-hd | 55.39 | 56.45 | +1.9% | 52.95–59.15 | 52.73–57.81 | 11% | 3/3 | noise |
| chain-30-hd | 4.383 | 4.354 | -0.7% | 4.34–4.426 | 4.327–4.382 | 2% | 2/2 | noise |
| wide-100-hd | 16.38 | 20.23 | +23.5% | 14.14–18.62 | 16.34–24.12 | 38% | 2/2 | noise |
| comp-100-hd | 37.75 | 29.55 | -21.7% | 34.34–41.16 | 29.48–29.62 | 18% | 2/2 | real |

Graph build (s)

| scenario | main median | m180 median | delta | main min–max | m180 min–max | spread | batches | verdict |
|---|---|---|---|---|---|---|---|---|
| mixed-100-hd | 0.2225 | 0.2005 | -9.9% | 0.199–0.2342 | 0.198–0.2075 | 16% | 3/3 | noise |
| chain-1000-tiny | 5.931 | 6.105 | +2.9% | 5.913–5.948 | 6.094–6.117 | 1% | 2/2 | real |
| comp-300-tiny | 0.7895 | 0.8176 | +3.6% | 0.789–0.7901 | 0.7964–0.8389 | 5% | 2/2 | noise |
| chain-30-hd | 0.05035 | 0.0559 | +11.0% | 0.0499–0.0508 | 0.0537–0.0581 | 8% | 2/2 | real |
| wide-100-hd | 0.2333 | 0.2209 | -5.3% | 0.2044–0.2621 | 0.2011–0.2408 | 25% | 2/2 | noise |
| comp-100-hd | 0.2195 | 0.2066 | -5.9% | 0.2018–0.2371 | 0.2059–0.2072 | 16% | 2/2 | noise |

Comp wall, frames 1-6 (s)

| scenario | main median | m180 median | delta | main min–max | m180 min–max | spread | batches | verdict |
|---|---|---|---|---|---|---|---|---|
| keying_grade | 7.84 | 7.92 | +1.0% | 7.78–7.9 | 7.73–7.92 | 2% | 3/3 | noise |
| cg_multipass | 7.96 | 8.41 | +5.7% | 7.94–8.26 | 7.9–8.57 | 8% | 3/3 | noise |
| defocus_retime | 52.08 | 51.28 | -1.5% | 49.65–53.39 | 50.24–55.94 | 11% | 3/3 | noise |

Conclusion. No scenario shows a regression beyond run-to-run noise. The matrix frame times of the two builds agree to within 1.5% on both tiny configurations and `chain:30`; the larger frame deltas (`mixed:100` -40%, `comp:100` -9%, `wide:100` +6%) all sit inside a spread of 12% to 88%, driven by single outlier batches (batch 1 and 3 `mixed:100` main at 6.8 and 9.8 s against 3.9 s in batch 2) on a 4-core host with intermittent foreign load. The three comps are within 1.5% to 5.7% of each other and inside their spreads, so ordinary composites are unchanged. The only deltas that pass the spread test are `chain:30` frame time (-3.2%, from two batches whose spread is 2%) and `comp:100` range wall (-21.7%, where m180's two batches agree to 0.5% and main's differ by 20%), both in M180's favour and neither a result to rely on with two batches; the graph-build rows that pass (`chain:1000` tiny +2.9%, `chain:30` hd +11%, 3 to 6 ms) are a few percent of an already small, sub-second-to-6 s phase. M180 therefore adds no measurable cost to graphs that contain no loop block; this comparison says nothing about footage-backed comps (no data) or graphs that use the loop block itself.

## Expression evaluation (2026-11-19, `fb8e9c983`, release AppImage of main)

Machine: cloud VM, 30 vCPU AMD EPYC 7B13, 49 GB RAM, RTX 3090, `NatronRenderer -b` with `QT_QPA_PLATFORM=offscreen`. Core count is recorded per row; the evaluations are timed from one Python thread.

Command (the `expr` spec of `run_matrix.sh`, run through a per-size loop on the VM, 3 frames, `tiny`, no range):

```
BENCH_TOPO=<topo> BENCH_N=<n> BENCH_RES=tiny BENCH_FRAMES=3 BENCH_RANGE=0 BENCH_NAMED=1 NatronRenderer -b tools/bench/graph_bench.py
```

Cold and warm are microseconds per `getValueAtTime` on one expression knob, averaged over every knob and 3 frames. Cold times frames past the rendered range, so the result cache is empty; warm repeats the same call at the same frame. Per-kind columns are cold microseconds per evaluation. First frame is the wall time of the first render (frame 1, which also builds the render graph); median frame is the median of the 3 timed frames after it.

| topo | N | cold (us/eval) | warm (us/eval) | cold by kind (us/eval) | first frame (s) | median frame (s) | cores |
|---|---|---|---|---|---|---|---|
| exprchain | 3 | 15.32 | 2.02 | frame 22.6, sibling 11.7 | 0.0704 | 0.0058 | 30 |
| exprchain | 30 | 11.44 | 1.99 | frame 21.4, sibling 11.1 | 0.1024 | 0.0252 | 30 |
| exprchain | 300 | 13.22 | 2.55 | frame 56.9, sibling 13.1 | 0.2503 | 0.1945 | 30 |
| exprchain | 1000 | 7.63 | 1.63 | frame 36.9, sibling 7.6 | 0.9699 | 0.9759 | 30 |
| exprchain | 5000 | 8.25 | 2.78 | frame 38.7, sibling 8.2 | 17.7322 | 17.9700 | 30 |
| exprfan | 3 | 20.81 | 2.08 | frame 36.2, sibling 13.1 | 0.0942 | 0.0049 | 30 |
| exprfan | 30 | 11.15 | 2.23 | frame 22.2, sibling 10.8 | 0.1007 | 0.0234 | 30 |
| exprfan | 300 | 9.42 | 1.76 | frame 28.2, sibling 9.4 | 0.1603 | 0.1392 | 30 |
| exprfan | 1000 | 5.97 | 1.19 | frame 25.6, sibling 6.0 | 0.3941 | 0.4544 | 30 |
| exprfan | 5000 | 7.12 | 1.58 | frame 30.4, sibling 7.1 | 2.8137 | 3.1116 | 30 |
| exprmixed | 3 | 12.47 | 1.68 | constant 14.3, frame 14.1, sibling 9.0 | 0.0718 | 0.0052 | 30 |
| exprmixed | 30 | 7.17 | 1.22 | clamp 8.1, constant 7.3, frame 6.0, sibling 7.4 | 0.0979 | 0.0225 | 30 |
| exprmixed | 300 | 11.37 | 2.56 | clamp 12.8, constant 9.8, frame 10.7, sibling 12.3 | 0.1973 | 0.1432 | 30 |
| exprmixed | 1000 | 10.31 | 2.44 | clamp 11.8, constant 9.0, frame 9.1, sibling 11.3 | 0.4367 | 0.4505 | 30 |
| exprmixed | 5000 | 7.70 | 2.24 | clamp 8.7, constant 6.8, frame 7.0, sibling 8.3 | 2.5375 | 3.1498 | 30 |
| exprmixed | 20000 | crashed | crashed | crashed | crashed | crashed | 30 |

`exprmixed` N=20000 crashed: NatronRenderer segfaulted (exit 139) in its first render, about 2 s after "Rendering started", before any expression was timed. Log: `exprmixed-20000.log` in the run directory `.local/vast/runs/cloud-gpu-20261119T175144Z/out/logs/`.

`exprmixed` N=20000 completes since M506 - Deep Expression Chain Crash made the scheduler-thread graph walks and cold region-of-definition queries depth-independent: release AppImage at 76f87c4231 on an Intel N100 (4 cores, 15 GB), `BENCH_RES=tiny BENCH_FRAMES=3`, graph build 319.7 s, warm-up frame 23.1 s, timed frames 25.0, 23.8 and 25.1 s.

### Go/no-go figures for M265

Cold expression time for one frame (cold us/eval times N, expression time only, no pixels):

| topo | N=1000 (ms) | N=5000 (ms) |
|---|---|---|
| exprchain | 7.6 | 41.2 |
| exprfan | 6.0 | 35.6 |
| exprmixed | 10.3 | 38.5 |

- Cold `exprmixed` N=5000 first-frame expression time before M263 - Expression Interpreter Overhead and M264 - Expression Result Cache: 38.5 ms, against the proposed 100 ms threshold for skipping M265 - Native Expression Evaluator. It is already below the threshold, and about 1.2% of the 3.15 s median frame.
- Cost per evaluation is roughly flat in N from 30 up (6 to 13 us cold, 1.2 to 2.8 us warm; N=3 is 12.5 to 20.8 us cold) for all three topologies, so expression time scales linearly: an extrapolation to N=20000 is about 150 ms, which the crash prevented measuring.
- The expression cost does not dominate. Frame time is 0.98 s (chain) against 0.45 s (fan, mixed) at N=1000 and 18 s against 3 s at N=5000, so graph depth, not evaluation, drives the `exprchain` growth.
- Cold is 3 to 10 times warm, so the result cache removes most of the per-call cost but both are single-digit microseconds.

## Expression evaluation after M263 - Expression Interpreter Overhead (2026-12-03)

Machine: cloud VM, 30 vCPU AMD Ryzen Threadripper PRO 5995WX, 98 GB RAM, RTX 3090, `NatronRenderer -b` with `QT_QPA_PLATFORM=offscreen`. Core count is 30 on every row; the evaluations are timed from one Python thread.

Before is the release AppImage of `feature/f12-expression-speed` at `42ed2fbd91` (main merged, before M263); after is M263 at `6de14f32df`. The two builds ran interleaved per point (sha256 of each AppImage in `appimages.sha256`). Run directory: `.local/vast/runs/cloud-gpu-20261203T083441Z/` (`out/results-expr-before.jsonl`, `out/results-expr-after.jsonl`, `out/host-cpus.txt`, `host.txt`).

Command (per topo and size, 5 repetitions per point and build, 6 frames, `tiny`, no range):

```
BENCH_TOPO=<topo> BENCH_N=<n> BENCH_RES=tiny BENCH_FRAMES=6 BENCH_RANGE=0 BENCH_NAMED=1 NatronRenderer -b tools/bench/graph_bench.py
```

Cold and warm are microseconds per `getValueAtTime` on one expression knob, as in the 2026-11-19 section. Each cell is the median over the 5 repetitions; for cold the (min-max) over the repetitions is shown. Ratio is after cold median over before cold median. Frame is the median over repetitions of each repetition's median frame wall time. This supersedes the single-pass matrix of run `.local/vast/runs/cloud-gpu-20261203T081932Z/`, which had no repetitions.

| topo | N | cold before (us/eval) | cold after (us/eval) | after/before | warm before (us/eval) | warm after (us/eval) | frame before (s) | frame after (s) |
|---|---|---|---|---|---|---|---|---|
| exprchain | 100 | 9.29 (8.16-9.50) | 9.19 (8.70-9.66) | 0.99 | 2.01 | 2.04 | 0.0464 | 0.0302 |
| exprchain | 1000 | 6.33 (5.01-6.78) | 6.57 (6.26-6.81) | 1.04 | 1.34 | 1.39 | 0.7836 | 0.7941 |
| exprchain | 5000 | 6.16 (6.09-6.27) | 6.17 (5.71-7.17) | 1.00 | 1.32 | 1.41 | 16.3004 | 15.4776 |
| exprfan | 100 | 9.03 (7.96-9.45) | 7.74 (3.95-11.39) | 0.86 | 2.02 | 1.50 | 0.0286 | 0.0347 |
| exprfan | 1000 | 6.50 (6.38-6.86) | 6.02 (4.96-6.56) | 0.93 | 1.35 | 1.26 | 0.3487 | 0.3527 |
| exprfan | 5000 | 6.47 (5.66-6.99) | 6.09 (5.74-6.55) | 0.94 | 1.59 | 1.40 | 2.5164 | 2.4937 |
| exprmixed | 100 | 8.37 (5.20-11.27) | 8.49 (7.58-8.77) | 1.01 | 2.02 | 1.99 | 0.0410 | 0.0415 |
| exprmixed | 1000 | 6.30 (4.44-6.62) | 5.47 (4.56-6.19) | 0.87 | 1.42 | 1.19 | 0.3459 | 0.3494 |
| exprmixed | 5000 | 5.77 (5.50-6.17) | 5.56 (5.38-6.79) | 0.96 | 1.57 | 1.34 | 2.3937 | 2.2721 |

Cold cost per evaluation at N=5000 over N=100, medians:

| topo | before | after |
|---|---|---|
| exprchain | 0.66 | 0.67 |
| exprfan | 0.72 | 0.79 |
| exprmixed | 0.69 | 0.65 |

### GIL wait sampling (P3.T1)

Run directory: `.local/vast/runs/cloud-gpu-20261203T081932Z/` (`out/gil-sampling.txt`), after build (M263), `exprmixed` N=1000, `tiny`, `BENCH_RANGE=274`, 30 cores, 60.9 s window.

- Threads excluding the main thread: max 118, mean 117.2.
- Method: `/proc` thread states sampled at about 17 Hz (1055 samples) and 96 `eu-stack` snapshots (11248 thread-samples).
- `/proc`: 1.8% of thread-samples running, 98.2% sleeping, 0.0% other.
- `eu-stack`: 27.1% running, 0.0% GIL wait, 72.9% other wait, of render-thread time. GIL-wait share of render-thread time and of active thread time: 0.0%.
- Caveat: Python-symbol frames were resolved in only 12 of the 11248 thread-samples, so the stack-based GIL figure is weak evidence on its own. The `/proc` running share of 1.8% alone rules out meaningful contention: with that few threads running at once, there is almost nothing for a GIL to serialise.
- The threshold for P3.T2 was 15% GIL-wait share. P3.T2 not implemented (below the 15% threshold).

### Conclusion

No topology or size regresses. `exprfan` and `exprmixed` cold medians per evaluation are 4-14% lower after M263 (ratio 0.86-0.96) except `exprmixed` N=100 (1.01), but most of these differences are within the run-to-run ranges of the repetitions. `exprchain` is unchanged (ratio 0.99-1.04). Frame-time differences are within noise at N=1000 and N=5000 (-5% to +1%); the N=100 frames take 30-50 ms and moved both ways (`exprchain` lower, `exprfan` higher) with no matching change in the per-evaluation cost.

The per-evaluation cost was already flat in N before M263 (N=5000 over N=100 is 0.66-0.72 before): the per-sibling prelude cost had been removed earlier. M263's direct-return and code-only sibling changes therefore leave the cost at about 6 us cold and 1.3-2 us warm per evaluation, dominated by the CPython call itself.

## Expression evaluation after M264 - Expression Result Cache (2026-12-03)

Machine: cloud VM, 30 vCPU AMD EPYC 7532, 98 GB RAM, RTX 3090, `NatronRenderer -b` with `QT_QPA_PLATFORM=offscreen`. Core count is 30 on every row; the evaluations are timed from one Python thread. This VM differs from the M263 run's VM, so compare the ratios within this run, not the absolute values across sections.

Before is the release AppImage of `feature/f12-expression-speed` at `56c39973fc` (with M263 - Expression Interpreter Overhead); after is M264 at `ed2e92417e`. The two builds ran interleaved per point (sha256 of each AppImage in `appimages.sha256`). Run directory: `.local/vast/runs/cloud-gpu-20261203T235110Z/` (`out/results-expr-before.jsonl`, `out/results-expr-after.jsonl`, `out/host-cpus.txt`, `host.txt`).

Command (per topo and size, 5 repetitions per point and build, 6 frames, `tiny`, no range):

```
BENCH_TOPO=<topo> BENCH_N=<n> BENCH_RES=tiny BENCH_FRAMES=6 BENCH_RANGE=0 BENCH_NAMED=1 NatronRenderer -b tools/bench/graph_bench.py
```

Cold and warm are microseconds per `getValueAtTime` on one expression knob, as in the 2026-11-19 section. Each cell is the median over the 5 repetitions, with the (min-max) over the repetitions in brackets. Ratio is after median over before median. Frame is the median over repetitions of each repetition's median frame wall time. `exprmixed` is the only topology with time-independent constant expressions.

Cold:

| topo | N | cold before (us/eval) | cold after (us/eval) | after/before |
|---|---|---|---|---|
| exprchain | 100 | 15.08 (14.69-16.01) | 15.99 (15.76-16.49) | 1.06 |
| exprchain | 1000 | 11.49 (11.38-12.07) | 11.65 (10.48-12.07) | 1.01 |
| exprchain | 5000 | 12.90 (12.61-14.62) | 13.47 (12.66-14.45) | 1.04 |
| exprfan | 100 | 15.10 (14.12-15.22) | 15.37 (8.79-15.51) | 1.02 |
| exprfan | 1000 | 11.48 (10.93-11.81) | 11.46 (7.94-11.61) | 1.00 |
| exprfan | 5000 | 12.99 (12.30-13.51) | 13.41 (12.97-13.94) | 1.03 |
| exprmixed | 100 | 13.92 (13.66-15.46) | 12.20 (11.86-12.55) | 0.88 |
| exprmixed | 1000 | 10.29 (9.96-10.66) | 9.34 (7.71-9.43) | 0.91 |
| exprmixed | 5000 | 11.73 (11.44-13.61) | 10.87 (10.56-11.14) | 0.93 |

Warm:

| topo | N | warm before (us/eval) | warm after (us/eval) | after/before |
|---|---|---|---|---|
| exprchain | 100 | 3.21 (3.10-3.32) | 3.21 (3.09-3.46) | 1.00 |
| exprchain | 1000 | 2.23 (2.16-2.37) | 2.21 (2.12-2.43) | 0.99 |
| exprchain | 5000 | 4.63 (4.53-4.76) | 4.80 (4.66-4.92) | 1.04 |
| exprfan | 100 | 3.21 (3.15-3.26) | 3.25 (1.43-3.40) | 1.01 |
| exprfan | 1000 | 2.29 (2.09-2.59) | 2.12 (1.56-2.22) | 0.93 |
| exprfan | 5000 | 4.56 (4.49-4.73) | 4.68 (4.57-4.86) | 1.02 |
| exprmixed | 100 | 3.21 (3.15-3.33) | 3.24 (3.16-3.33) | 1.01 |
| exprmixed | 1000 | 2.28 (2.18-2.42) | 2.37 (1.89-2.43) | 1.04 |
| exprmixed | 5000 | 4.62 (4.40-5.01) | 4.54 (4.45-4.61) | 0.98 |

Frame time and first-frame expression time:

| topo | N | frame before (s) | frame after (s) | cold first-frame expression time after (ms) |
|---|---|---|---|---|
| exprchain | 100 | 0.0731 | 0.0736 | 1.6 |
| exprchain | 1000 | 1.1924 | 1.1943 | 11.7 |
| exprchain | 5000 | 28.5642 | 28.9581 | 67.4 |
| exprfan | 100 | 0.0662 | 0.0663 | 1.5 |
| exprfan | 1000 | 0.4740 | 0.4840 | 11.5 |
| exprfan | 5000 | 3.3764 | 3.3845 | 67.0 |
| exprmixed | 100 | 0.0573 | 0.0582 | 1.2 |
| exprmixed | 1000 | 0.4857 | 0.4769 | 9.3 |
| exprmixed | 5000 | 3.1738 | 3.2231 | 54.4 |

`exprmixed` cold by expression kind (`expr_by_kind`, us/eval, median with (min-max)):

| N | kind | before | after | after/before |
|---|---|---|---|---|
| 100 | constant | 12.01 (11.56-13.28) | 4.08 (3.54-4.46) | 0.34 |
| 100 | frame | 12.58 (11.95-13.95) | 12.88 (12.56-13.32) | 1.02 |
| 100 | sibling | 15.75 (15.22-17.09) | 15.73 (15.20-16.31) | 1.00 |
| 100 | clamp | 16.09 (15.47-17.51) | 16.51 (15.71-16.70) | 1.03 |
| 1000 | constant | 8.64 (8.39-8.94) | 2.90 (2.40-2.96) | 0.34 |
| 1000 | frame | 9.22 (8.85-9.63) | 9.75 (8.01-9.88) | 1.06 |
| 1000 | sibling | 11.49 (11.24-11.92) | 12.16 (10.10-12.24) | 1.06 |
| 1000 | clamp | 11.84 (11.35-12.26) | 12.54 (10.35-12.64) | 1.06 |
| 5000 | constant | 9.96 (9.69-11.56) | 4.37 (4.24-4.45) | 0.44 |
| 5000 | frame | 11.16 (10.85-12.73) | 11.77 (11.43-12.05) | 1.05 |
| 5000 | sibling | 12.81 (12.54-14.76) | 13.37 (13.06-13.84) | 1.04 |
| 5000 | clamp | 12.95 (12.65-15.40) | 13.93 (13.50-14.23) | 1.08 |

### M262 go/no-go figure

Cold `exprmixed` N=5000 first-frame expression time after M264 is 54.4 ms (median of 5; `expr_cold_ms_per_frame`), against the proposed 100 ms threshold for skipping M265 - Native Expression Evaluator. It is below the threshold, but the user chose to keep M265 - Native Expression Evaluator anyway (decision recorded 2026-12-03).

### Conclusion

`exprmixed`, the only topology with time-independent constant expressions, is 7-12% lower cold per evaluation (ratio 0.88-0.93 across N=100, 1000 and 5000). The whole gain is the constant kind, which drops to 0.34-0.44 of its previous cost (4.08, 2.90 and 4.37 us); the frame, sibling and clamp kinds are unchanged within the repetition ranges (ratios 1.00-1.08, with ranges overlapping), because their results depend on the frame or on other knobs and so are still evaluated on the first read of a frame.

Warm is unchanged (ratios 0.93-1.04 for every topology and size), because the time-keyed cache already served repeated same-frame reads before M264. `exprchain` and `exprfan` are within run-to-run noise (cold ratios 1.00-1.06, warm 0.93-1.04); the repetition ranges overlap. No topology regresses beyond noise, and frame times differ by at most 3% (28.56 s against 28.96 s for `exprchain` N=5000 is +1.4%; the largest, `exprfan` N=1000, is +2.1%).

## Roto render (2026-11-21, 48f1f34a7)

M299 - Roto Render Performance baseline, `tools/bench/roto_render_bench.sh` with its default matrix (12 frames per scenario, 8-frame checkerboard plate, uncompressed EXR Write), on a Vast.ai VM: AMD EPYC 7C13, 30 vCPUs, 49 GB RAM, RTX 4090 (driver 580.95.05). Build: the release AppImage of 48f1f34a7 (sha256 f1bf90d1…2d1824d), run dir `.local/vast/runs/cloud-gpu-20261121T005440Z`. The records are `baselines/roto-render.jsonl`, the unprofiled pass; a second pass with `BENCH_ROTO_PROFILE=1` gave the stage profile below.

Columns: the cold first frame, the median and p95 of frames 2-12, and frame 12 rendered again after one shape's colour changes and after the upstream Grade's multiply changes. The same scenario differed by up to 7% between the two passes (11% with one shape), so read smaller deltas as noise.

Six records are left out of the baseline file: RotoPaint with 300 shapes at UHD (all four), and keyed RotoPaint with 300 shapes at 2K (feather 0 and 20). Each ran right after the identical Roto scene, and the disk cache tier persists across processes, so those runs reused whole global Merge outputs: their frames fall to 1.2-1.4 s, 2.3 s or 3.3 s, depending on how many of the five Merges hit, where the Roto runs take a steady 5.0-5.5 s. Until the bench gives each run its own empty disk cache (`NATRON_DISK_CACHE_PATH`), compare only scenarios that ran first in their pass.

The stroke scenarios are missing: `tools/bench/gui/make_roto_strokes.py` exited 1 twice on the VM without writing results, so no stroke project was painted.

Roto, 2K (2048x1080), seconds

| shapes | feather | motion | cold | median | p95 | edit colour | edit Grade | peak RSS (GB) |
|---|---|---|---|---|---|---|---|---|
| 1 | 0 | still | 0.183 | 0.145 | 0.162 | 0.131 | 0.140 | 3.1 |
| 1 | 0 | keyed | 0.185 | 0.152 | 0.167 | 0.108 | 0.137 | 3.1 |
| 1 | 20 | still | 0.181 | 0.136 | 0.159 | 0.132 | 0.176 | 3.2 |
| 1 | 20 | keyed | 0.174 | 0.139 | 0.152 | 0.123 | 0.126 | 3.1 |
| 30 | 0 | still | 0.380 | 0.391 | 0.419 | 0.250 | 0.242 | 3.9 |
| 30 | 0 | keyed | 0.402 | 0.373 | 0.415 | 0.212 | 0.226 | 4.0 |
| 30 | 20 | still | 0.416 | 0.418 | 0.433 | 0.201 | 0.201 | 4.0 |
| 30 | 20 | keyed | 0.492 | 0.394 | 0.433 | 0.215 | 0.216 | 4.0 |
| 100 | 0 | still | 0.897 | 0.865 | 0.884 | 0.383 | 0.380 | 6.5 |
| 100 | 0 | keyed | 0.855 | 0.848 | 0.891 | 0.371 | 0.362 | 6.6 |
| 100 | 20 | still | 1.013 | 1.014 | 1.061 | 0.355 | 0.380 | 7.6 |
| 100 | 20 | keyed | 0.992 | 0.988 | 1.065 | 0.417 | 0.387 | 7.6 |
| 300 | 0 | still | 2.188 | 2.244 | 2.345 | 0.761 | 0.769 | 14.3 |
| 300 | 0 | keyed | 2.194 | 2.187 | 2.267 | 0.792 | 0.744 | 14.4 |
| 300 | 20 | still | 2.594 | 2.637 | 2.723 | 0.890 | 0.901 | 16.9 |
| 300 | 20 | keyed | 2.610 | 2.669 | 2.739 | 0.825 | 0.828 | 17.2 |

Roto, UHD (3840x2160), seconds

| shapes | feather | motion | cold | median | p95 | edit colour | edit Grade | peak RSS (GB) |
|---|---|---|---|---|---|---|---|---|
| 1 | 0 | still | 0.393 | 0.461 | 0.495 | 0.348 | 0.456 | 8.6 |
| 1 | 0 | keyed | 0.427 | 0.459 | 0.708 | 0.336 | 0.455 | 8.6 |
| 1 | 20 | still | 0.426 | 0.391 | 0.505 | 0.451 | 0.342 | 8.6 |
| 1 | 20 | keyed | 0.413 | 0.402 | 0.548 | 0.459 | 0.456 | 8.6 |
| 30 | 0 | still | 1.018 | 0.943 | 0.965 | 0.647 | 0.631 | 12.0 |
| 30 | 0 | keyed | 0.987 | 0.939 | 1.010 | 0.683 | 0.579 | 11.9 |
| 30 | 20 | still | 1.112 | 0.985 | 1.065 | 0.674 | 0.580 | 12.6 |
| 30 | 20 | keyed | 0.916 | 0.855 | 0.969 | 0.637 | 0.650 | 12.5 |
| 100 | 0 | still | 1.989 | 1.937 | 1.986 | 1.063 | 0.957 | 22.0 |
| 100 | 0 | keyed | 1.929 | 1.977 | 2.111 | 1.059 | 0.977 | 22.1 |
| 100 | 20 | still | 2.136 | 2.180 | 2.238 | 0.961 | 0.973 | 23.8 |
| 100 | 20 | keyed | 2.082 | 2.024 | 2.181 | 0.950 | 1.036 | 23.9 |
| 300 | 0 | still | 5.113 | 5.113 | 5.213 | 2.327 | 2.208 | 38.8 |
| 300 | 0 | keyed | 5.114 | 5.004 | 5.126 | 3.424 | 2.771 | 37.7 |
| 300 | 20 | still | 5.502 | 5.516 | 5.869 | 2.160 | 2.152 | 37.5 |
| 300 | 20 | keyed | 5.429 | 5.409 | 5.609 | 2.337 | 2.245 | 37.8 |

RotoPaint, 2K (2048x1080), seconds

| shapes | feather | motion | cold | median | p95 | edit colour | edit Grade | peak RSS (GB) |
|---|---|---|---|---|---|---|---|---|
| 1 | 0 | still | 0.157 | 0.134 | 0.140 | 0.097 | 0.103 | 3.0 |
| 1 | 0 | keyed | 0.183 | 0.130 | 0.149 | 0.124 | 0.123 | 3.1 |
| 1 | 20 | still | 0.170 | 0.137 | 0.159 | 0.131 | 0.122 | 3.1 |
| 1 | 20 | keyed | 0.164 | 0.131 | 0.153 | 0.098 | 0.126 | 3.1 |
| 30 | 0 | still | 0.382 | 0.373 | 0.387 | 0.197 | 0.221 | 3.9 |
| 30 | 0 | keyed | 0.411 | 0.358 | 0.393 | 0.188 | 0.197 | 3.9 |
| 30 | 20 | still | 0.440 | 0.400 | 0.421 | 0.232 | 0.215 | 4.0 |
| 30 | 20 | keyed | 0.397 | 0.400 | 0.456 | 0.191 | 0.196 | 4.0 |
| 100 | 0 | still | 0.876 | 0.878 | 0.906 | 0.365 | 0.329 | 6.6 |
| 100 | 0 | keyed | 0.880 | 0.856 | 0.894 | 0.362 | 0.349 | 6.7 |
| 100 | 20 | still | 0.984 | 1.021 | 1.061 | 0.396 | 0.381 | 7.6 |
| 100 | 20 | keyed | 1.018 | 0.982 | 1.053 | 0.368 | 0.373 | 7.4 |
| 300 | 0 | still | 2.213 | 2.281 | 2.375 | 0.773 | 0.759 | 14.2 |
| 300 | 20 | still | 2.522 | 2.623 | 2.694 | 0.793 | 0.789 | 17.1 |

RotoPaint, UHD (3840x2160), seconds

| shapes | feather | motion | cold | median | p95 | edit colour | edit Grade | peak RSS (GB) |
|---|---|---|---|---|---|---|---|---|
| 1 | 0 | still | 0.403 | 0.452 | 0.489 | 0.343 | 0.450 | 8.6 |
| 1 | 0 | keyed | 0.430 | 0.460 | 0.508 | 0.435 | 0.333 | 8.6 |
| 1 | 20 | still | 0.413 | 0.377 | 0.493 | 0.374 | 0.339 | 8.6 |
| 1 | 20 | keyed | 0.384 | 0.371 | 0.461 | 0.448 | 0.353 | 8.6 |
| 30 | 0 | still | 0.936 | 0.944 | 0.976 | 0.551 | 0.558 | 12.0 |
| 30 | 0 | keyed | 0.927 | 0.927 | 0.958 | 0.642 | 0.620 | 12.0 |
| 30 | 20 | still | 0.922 | 0.934 | 0.976 | 0.633 | 0.569 | 12.5 |
| 30 | 20 | keyed | 1.006 | 0.876 | 0.980 | 0.618 | 0.642 | 12.5 |
| 100 | 0 | still | 1.990 | 1.953 | 2.041 | 1.170 | 1.112 | 22.0 |
| 100 | 0 | keyed | 2.045 | 2.038 | 2.119 | 1.193 | 1.126 | 22.1 |
| 100 | 20 | still | 2.192 | 2.127 | 2.184 | 1.210 | 1.194 | 23.8 |
| 100 | 20 | keyed | 2.166 | 2.080 | 2.328 | 0.973 | 1.001 | 23.8 |

### Profile: 100 shapes at UHD

`NATRON_ROTO_RENDER_PROFILE` stage times, averaged over the frames of the profiled pass that rasterised all 100 masks (11 of 11 later frames for Roto). The `tree` stage contains the mask renders. The Merge compositing row is the `tree` time of the edit-Grade render, which fetches no masks, minus about 25 ms for the Grade (the one-shape edit-Grade `tree` time). The per-item node row is what remains of `tree` after the masks and the Merge: each item's Roto effect node copying its mask into an RGBA output, plus the per-node render overhead. Shares are of the unprofiled median frame (2.180 s still, 2.024 s keyed).

| stage | still f20 (ms) | share | keyed f20 (ms) | share |
|---|---|---|---|---|
| Merge compositing (global Merge, 100 A inputs) | 658 | 30% | 649 | 32% |
| outside RotoPaint (Read, Write encode, render call) | 490 | 22% | 355 | 18% |
| per-item effect nodes (inferred) | 409 | 19% | 404 | 20% |
| mask conversion (alpha to RGBA with colour) | 303 | 14% | 301 | 15% |
| feather raster | 82 | 3.7% | 82 | 4.0% |
| mask, unattributed | 77 | 3.5% | 77 | 3.8% |
| fill raster | 39 | 1.8% | 38 | 1.9% |
| feather quads and rasteriser setup | 36 | 1.6% | 39 | 1.9% |
| polygon evaluation | 31 | 1.4% | 24 | 1.2% |
| Grade | ~25 | 1.1% | ~25 | 1.2% |
| mask allocation | 21 | 0.9% | 21 | 1.0% |
| RotoPaint copy-out | 8 | 0.4% | 8 | 0.4% |
| mask cache lookup | 1.8 | 0.1% | 1.8 | 0.1% |
| per-render setup (tree nodes, bottom Merge) | 0.33 | <0.1% | 0.33 | <0.1% |

The 100 masks together take 590 ms (27%) still and 583 ms keyed. Feather 0 changes only the raster rows (feather 37 ms, conversion 255 ms). RotoPaint matches Roto to within the noise.

Cache behaviour, from the profile records:

- Every mask lookup missed: 0 hits in all 32 profiled scenarios. Still shapes rasterise again on every frame, as the frame in the mask key predicts.
- After a Grade edit no mask is requested at all: the global Merge renders again and takes each item's effect-node output from the cache, whose hash does not follow the Grade. The colour edit rasterises exactly one mask.
- An unchanged re-render of frame 12 takes 0.29 s at UHD: Write and the render call with everything cached.
- Peak RSS reaches 22-24 GB with 100 shapes at UHD and 38-40 GB with 300: every item caches an RGBA float mask and an RGBA float effect output per frame.

Stack samples (`sample_stacks_gdb.sh`, 25 samples each on the 100-shape UHD still and keyed cases) carry no Natron symbols, because the AppImage is stripped, so they rank nothing. They do show occupancy: 1.6 busy threads per sample (still) and 4.1 (keyed) of 30, so the Roto tree renders almost serially. The 300-stroke sample did not run, for want of its project.

### Profile 2026-12-31: 100 shapes at UHD with the direct composite

M663 - Roto Still Frame And Edit Speed, on main after M299 - Roto Render Performance. Build: a `--debug-symbols` release AppImage of branch `milestone/m663-roto-still-frame-and-edit-speed` at 2d83758f93 plus the sampler's debug-file directory change (42a0da9d51), which is main plus bench changes only. VM: Vast.ai, Intel Xeon E5-2673 v4 @ 2.30 GHz, 38 vCPUs (`nproc` 38), 49 GB RAM, RTX 3060 12 GB (driver 580.95.05), Ubuntu 22.04. Run dir `.local/vast/runs/m663-20261231T074958Z`.

Commands: `BENCH_ROTO_PROFILE=1 BENCH_ROTO_COUNTS=100 BENCH_ROTO_RES=uhd BENCH_ROTO_MOTIONS=still tools/bench/roto_render_bench.sh`, then `BENCH_ROTO_LOOP=later|edit_color|edit_grade` loops of the Roto feather-0 case, each sampled for 8 s with `sample_stacks_gdb.sh` (11-12 samples, gdb resolving the debug symbols). The profiled run's frames, seconds:

| node | feather | median | p95 | edit colour | edit Grade | unchanged re-render | peak RSS (GB) |
|---|---|---|---|---|---|---|---|
| Roto | 0 | 1.216 | 1.477 | 0.968 | 0.967 | 0.243 | 5.8 |
| Roto | 20 | 1.266 | 1.384 | 1.281 | 1.277 | 0.291 | 5.9 |
| RotoPaint | 0 | 1.144 | 1.286 | 0.948 | 1.101 | 0.251 | 5.7 |
| RotoPaint | 20 | 1.254 | 1.361 | 1.209 | 1.190 | 0.307 | 5.9 |

All 1000 mask lookups of each case's later frames hit the cache. Peak RSS fell from 22-24 GB to 5.7-5.9 GB since 2026-11-21.

Later frame (frames 2-11), Roto feather 0, median 1216 ms. The stage rows are `NATRON_ROTO_RENDER_PROFILE`; the rest comes from the unchanged re-render and the stack samples:

| cost | ms | share |
|---|---|---|
| direct-composite fold (`renderConcatenatedTree` band loop) | ~675 | ~55% |
| Write and the render call with everything cached (unchanged re-render) | 243 | 20% |
| Read decode of the 16-bit half EXR plate, Grade, scheduling (remainder) | ~235 | ~19% |
| RotoPaint other | 46 | 3.8% |
| mask fetch other | 9 | 0.7% |
| mask cache lookups | 4.5 | 0.4% |
| per-render setup | 0.5 | <0.1% |
| RGBA conversion of masks (`mask conversion`) | 0 | 0% |

The "RotoPaint tree" stage (690 ms, 57%) is the fold plus the mask fetches on its thread. The feather-20 and RotoPaint cases rank the same (tree 52-57%).

Where the fold's time goes, by busy thread-samples inside `renderConcatenatedTree` (later / edit colour / edit Grade; 147 / 204 / 202 samples):

| frame | later | edit colour | edit Grade |
|---|---|---|---|
| `gatherAlpha` (per-chunk alpha gather in `NativeMergeOp::step`) | 42% | 38% | 44% |
| `NativeMergeOp::step` itself (`allZero` tests) | 31% | 43% | 35% |
| libc `memcpy`/`memset` under `step` (identity copy of B) | 17% | 12% | 15% |
| `DirectFoldInput::readRow` with `readSourceRow` (item and B rows to RGBA float) | 7% | 6% | 6% |
| `MergeOps` row functions (the actual over) | 2% | 1% | 0.5% |

The operator itself is 2% or less of the fold. Every item reads, gathers, tests and copies a full window-wide row for every row of the window. A shape's region is about 600x600 px (radius 0.12 of the height), 4% of the UHD window, so about 96% of that work passes B through unchanged where A is transparent. The cost grows with items x window area, not with what the items cover.

Wall share by sample (each sample is one moment; ±1 sample is ±9%):

| frame | fold | Read decode | Write | other |
|---|---|---|---|---|
| later (10 samples) | 6 (60%) | 2 (20%) | 1 (10%) | 1 (10%, Bezier bbox for the RoD) |
| edit colour (11) | 7 (64%) | 0 | 4 (36%) | 0 |
| edit Grade (11) | 8 (73%) | 0 | 2 (18%) | 1 (9%, `Image::pasteFromForDepth`) |

In the edit frames the plate is cached, so the fold and the Write are nearly all of it: the unchanged re-render (0.24-0.31 s, 25%) is the Write floor, and the fold takes most of the other 0.7-1.0 s.

Thread occupancy, of 38: CPU seconds over wall 21.8 (later), 21.8 (edit colour), 25.9 (edit Grade); busy threads per sample 19.8, 19.9 and 19.6. Fold samples run 36-38 busy threads, Read decode samples 32-34, Write samples 1-5. M299's serial tree (1.6 of 30) is gone; the idle share is now the serial EXR Write.

`analyze_stacks.py` counts threads blocked in `pthread_cond_wait` and in TBB's `binary_semaphore::P` (a `syscall` frame) as busy, so its "busy" lists and the summary's buckets (which put 96-98% in "Read/plate") are wrong for this build. The tables above drop those threads and attribute each by `renderConcatenatedTree`, `NativeRead`, `OiioWrite`/`Imf_3_4` output frames.
