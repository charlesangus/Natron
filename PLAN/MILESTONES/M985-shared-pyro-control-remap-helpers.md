# M985 - Shared Pyro Control Remap Helpers

Size M. Stub; elaborate at claim.

Goal: one shared control-field remap for the pyro microsolvers, on both CPU and GPU. Today every pyro Slang kernel (shape, combustion, dissipate, vortex, sharpen, limit) carries its own copy of the control remap (range, remap ramp), and about 12 files under `Engine/Nodes/Pyro` and `Engine/Geo/Pyro` repeat the C++ helpers that read the control knobs and dispatch the remap.

Origin: deferred review finding on PR #768 (M889 - Pyro Sharpen And Speed Limit Microsolvers). Sharing them was a refactor across several milestones, so it was out of that PR's scope.

Approach hints: a Slang module (or include) with the remap function, imported by each pyro kernel; a C++ helper in `Engine/Geo/Pyro/PyroControlField.{h,cpp}` used by every microsolver node. Every pyro test that covers control fields must stay green, and GPU must still match CPU.

Best done after the F35 - Pyro members that add microsolvers have merged, so no open branch conflicts with it.

Blocked on: the F35 - Pyro microsolver members merging (Deps M885, M886, M887, M889).
