# M880 - ncnn Inference Switch UAT Round 1

Fixes the F49 - ncnn Inference Switch UAT feedback from 2026-12-18, given by the user on the AppImage in build/appimages (Natron-f49-ncnn-inference-switch). Member of F49. It branches from `feature/f49-ncnn-inference-switch` (PR #649) and merges back into it.

## Feedback (user, 2026-12-18, verbatim)

- abort is slow/doesn't work (tested bsrgan 2x on cpu)
- download model should be greyed out/hidden if it's downloaded already
- rawnind utnet2 linear gave junk data (huge negative values), tested on vulkan (too slow to use cpu)
- nind unet worked but gave junk data around frame edges
- nafnet sidd worked (no action)

## Scope

**In:** the four defects above.

**Out:** new models or backends.

## Tasks

Elaborated after diagnosis.

## Decisions
