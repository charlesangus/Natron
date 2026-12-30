# M1165 - Expose Remaining MoonRay Settings

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

Blocked on: elaboration at claim time; which of the listed variables Natron already drives (camera, frame rate, motion blur) needs checking first.

The user expects every MoonRay scene variable an artist would tune for a final render to be a knob (2026-12-29, answering M995 - Indirect Clamp Off By Default: "I thought we were already exposing all relevant renderer settings?"). `Engine/Nodes/Scene/MoonRaySettings.cpp` exposes a hand-picked set. M995's implementer listed what scene_rdl2 `lib/scene/rdl2/SceneVariables.cc` (pin d3da03498c) declares that is not exposed yet:

- Sampling and adaptive: `sampling_mode` (enum), `min_adaptive_samples` 16, `max_adaptive_samples` 4096, `target_adaptive_error` 10, `light_sampling_mode` (enum), `light_sampling_quality` 0.5, `lock_frame_noise` false.
- Depth, clamping, thresholds: `max_presence_depth` 16, `max_hair_depth` 5, `max_subsurface_per_path` 1, `sample_clamping_depth` 1, `roughness_clamping_factor` 0, `russian_roulette_threshold` 0.0375, `transparency_threshold` 1, `presence_threshold` 0.999, `presence_quality` 0.75, `texture_blur` 0, `disable_optimized_hair_sampling` false.
- Volumes: `volume_quality` 0.5, `volume_shadow_quality` 1, `volume_illumination_samples` 4, `volume_opacity_threshold` 0.995, `volume_overlap_mode` (enum, SUM), `volume_attenuation_factor` 0.65, `volume_contribution_factor` 0.65, `volume_phase_attenuation_factor` 0.5, `volume_indirect_samples` 0.
- Motion blur and camera: `motion_steps`, `slerp_xforms` false, `enable_dof` true, `scene_scale` 0.01, `fps` 24 (some may already be driven by Natron's own camera or frame rate; check before exposing).
- Feature switches: `enable_displacement`, `enable_subsurface_scattering`, `enable_shadowing` (true), `enable_presence_shadows`, `lights_visible_in_camera`, `propagate_visibility_bounce_type` (false), `shadow_terminator_fix` (enum, OFF), `enable_max_geometry_resolution` false, `max_geometry_resolution`.
- Deep and caches: `deep_curvature_tolerance` 45, `deep_id_attribute_names`, `crypto_uv_attribute_name`, `cryptomatte_multi_presence` false, `texture_cache_size` 4000 MB, `texture_file_handles` 24000.

Not worth exposing: checkpoint/resume, output and file paths, distribution (`machine_id`, `task_distribution_type`, tile orders), `fatal_*` and debug variables, `deep_format`.

Also check: `max_mirror_depth` is exposed with a Natron default of 8, while this source's default is 3. Either a deliberate choice (find it in Decisions) or a mismatch to fix.

## Scope

**In:**
- A knob for every variable above that Natron does not already drive itself, at MoonRay's own default, grouped with the existing MoonRay settings, with tooltips.
- The knob list and layout tests (`Tests/Scene/USDRenderMoonRay_Test.cpp` `moonRayScriptNames()`/`moonRayLayout()`, `Tests/gui/m253_render_settings_layout.py`) and a scene-variable round-trip test per group.

**Assumptions:**
- The same audit for Cycles' render settings may be worth doing; not in this milestone.
