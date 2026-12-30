# MaterialX closures: approximate and flag

2026-12-30, user, for F71 - MaterialX Closures And Bumps. Asked whether to support only what a renderer can do exactly, the user chose to keep the approximations and flag them. Each closure still translates when MoonRay or Cycles can only approximate it, and every approximated input is reported as an approximation note on the material, the pattern Cycles already uses for `ND_layer_bsdf`. Nothing approximated is silent.

The known MoonRay approximations at the time were these: `dielectric_bsdf` loses its tint in R mode and ignores thin film, `sheen_bsdf` becomes MoonRay's velvet in both modes, `subsurface_bsdf` ignores anisotropy and reads radius as the diffuse mean free path, `burley_diffuse_bsdf` loses its retro-reflection, `generalized_schlick_bsdf` drops `color82` and the exponent, and `conductor_bsdf` uses MoonRay's placeholder average Fresnel. Cycles' `heighttonormal` stays the Bump-node approximation accepted on 2026-12-26.

The alternatives were rejected. Strict support with input-conditional translation would still leave most Tantive IV materials magenta in MoonRay, since sheen and subsurface sit in their main stacks. Dropping the MoonRay closure shaders would leave Blender BSDF stacks unsupported in MoonRay.
