# 2026-12-30 — MoonRay gets closure shaders in our fork

MaterialX materials built from BSDFs, which is how Blender exports every Principled BSDF, render in MoonRay through new closure shaders in our MoonRay fork (user). Each MaterialX closure becomes its own material shader, and MoonRay's BSDF builder learns to mix whole stacks of lobes. The alternative was to map each stack onto `DwaBaseMaterial` and each mix onto `DwaLayerMaterial` in the translator. That needs no fork change, but it blends roughness, normals and colours instead of lobes, and any stack of another shape stays magenta. The cost accepted is C++ and ISPC code to maintain in the fork.

The translation stays automatic at render time, as `2026-11-15-materialx-via-native-translation.md` set out, and the USD is never changed. Surfaces that already map onto `DwaBaseMaterial` (OpenPBR, standard_surface and the rest) stay there. `heighttonormal` needs no fork change. The work is F71 - MaterialX Closures And Bumps.
