# LensFlare controls audit

Every field of the `Project` model in realflare v1.0.3 (`flare/api/project/model.py`, GPL-3.0-or-later) against the LensFlare node. Knob script names are the node's; `light<N>` stands for each light's number. Defaults differ where the scope's decisions say sizes are derived from the sensor and the lens and the defaults are tuned so a default render looks like realflare's default project (user, 2026-11-16, "Derive sizes physically, match realflare's look").

Owners: M466 - LensFlare Ghost Tracing (this node), M467 - LensFlare GPU Ghosts, M468 - LensFlare Starburst, M469 - LensFlare Layers And Diagram, M470 - LensFlare From USD Lights, M471 - Lens Browser Previews.


## Project

| realflare field | Our knob | Our default | realflare default | Owner or decision |
|---|---|---|---|---|
| `version` | none | - | `''` | Project file format version; Natron's own project serialisation carries versions, so no knob exists (scope: Out, output and project handling is Natron's) |
| `preprocess` (`Preprocess.divisions`) | none | 16, a fixed constant | 64 | M466 - LensFlare Ghost Tracing, `LensFlareGhosts` preprocess traces at `kPreprocessDivisions` = 16 as the P2.T1 approach states; the scope's raytracing list does not expose it, so it is an internal constant |

## Output (`Project.output`)

| realflare field | Our knob | Our default | realflare default | Owner or decision |
|---|---|---|---|---|
| `output.layer` | `output` (Comp, Flare, Starburst, Ghost, Ghost Aperture, Starburst Aperture, Diagram) | Comp | `comp` | Ported: M469 - LensFlare Layers And Diagram; swaps what RGBA shows, while the five extra layers carry their images whatever it shows |
| `output.path` | Write node | - | `''` | Scope Out: realflare's output path, write, frame and render-to-disk are covered by Natron's Write node |
| `output.write` | Write node | - | `False` | Scope Out: same decision |
| `output.frame` | Natron's timeline and animated knobs | - | `0` | Scope Out: same decision |

## Flare tab: light (`Project.flare.light`)

| realflare field | Our knob | Our default | realflare default | Owner or decision |
|---|---|---|---|---|
| `light.intensity` | `light<N>Intensity` | 1 | 1 | M466 - LensFlare Ghost Tracing |
| `light.illuminant` | `light<N>Illuminant` | D65 | `D65` | M466 - LensFlare Ghost Tracing (choice of the shared CIE illuminants) |
| `light.position` | `light<N>Position` (2D, viewer handle) | format centre | (0, 0) | M466 - LensFlare Ghost Tracing; several lights are numbered groups (scope, user 2026-11-16). USD-driven lights: M470 - LensFlare From USD Lights |
| (no realflare field) | `light<N>Enabled`, `light<N>Tint`, `addLight`, `removeLight<N>`, `lights` | on, 1, -, - | - | M466 - LensFlare Ghost Tracing; per-light controls beyond realflare's single light |

## Flare tab: lens (`Project.flare.lens`)

| realflare field | Our knob | Our default | realflare default | Owner or decision |
|---|---|---|---|---|
| `lens.vendor` | `lensModel` (Database) with `lens` | Database | `''` | M466 - LensFlare Ghost Tracing through the shared lens knobs; the lens identifier carries the vendor |
| `lens.lens` | `lens` | Nikon/Nikon AF Zoom-Nikkor 28-85mm f3.5-4.5 | `''` (the default project loads the same Nikon lens) | M466 - LensFlare Ghost Tracing; lens browsing and thumbnails: M471 - Lens Browser Previews |
| (no realflare field) | `lensFile` | empty | - | M466 - LensFlare Ghost Tracing (From File model) |
| `lens.glass` | `glassVendor` | Schott | `Schott` | M466 - LensFlare Ghost Tracing |
| `lens.coatings` | `coatings` table (Surface, Wavelength, IOR) | filled from the seed | `()` | M466 - LensFlare Ghost Tracing |
| `lens.wavelength` | `coatingWavelengthRange` | (390, 730) | (390, 730) | M466 - LensFlare Ghost Tracing |
| `lens.ior` | `coatingIorRange` | (1.38, 2.2) | (1.38, 2.2) | M466 - LensFlare Ghost Tracing |
| (no realflare field) | `coatingSeed`, `randomizeCoatings` | 0, - | - | M466 - LensFlare Ghost Tracing; realflare's randomise action becomes a seed |
| `lens.abbe_offset` | `abbeOffset` | 0 | 0 | M466 - LensFlare Ghost Tracing |

## Flare tab: camera (`Project.flare.camera`)

| realflare field | Our knob | Our default | realflare default | Owner or decision |
|---|---|---|---|---|
| `camera.sensor_size` | `sensorSize` (2D, mm) | (36, 24) | (36, 24) | M466 - LensFlare Ghost Tracing; only the width is used, the height follows the format's aspect ratio |
| `camera.fstop` | `fStop` | 2.8 | 22.0 | M466 - LensFlare Ghost Tracing; the scope sets 2.8 so the default render looks like realflare's default project |

## Flare tab: raytracing (`Project.flare.raytracing`)

| realflare field | Our knob | Our default | realflare default | Owner or decision |
|---|---|---|---|---|
| `raytracing.wavelength_count` | `wavelengths` | 5 | 1 | M466 - LensFlare Ghost Tracing; default tuned per the decision above |
| `raytracing.wavelength_sub_count` | `subWavelengths` | 1 | 1 | M466 - LensFlare Ghost Tracing |
| `raytracing.min_divisions` | `minDivisions` | 16 | 4 | M466 - LensFlare Ghost Tracing; default tuned per the decision above |
| `raytracing.max_divisions` | `maxDivisions` | 64 | 64 | M466 - LensFlare Ghost Tracing |
| `raytracing.min_area` | `minArea` | 0.01 | 0.01 | M466 - LensFlare Ghost Tracing |
| `raytracing.min_sliver` | `minSliver` | 0.1 | 0 | M466 - LensFlare Ghost Tracing; default tuned per the decision above |
| `raytracing.cull_percentage` | `cullPercentage` (fraction 0 to 1) | 0.5 | 0.5 | M466 - LensFlare Ghost Tracing |
| `raytracing.use_aspheric` | `useAspheric` | on | True | M466 - LensFlare Ghost Tracing |

## Flare tab: render (`Project.flare.render`)

| realflare field | Our knob | Our default | realflare default | Owner or decision |
|---|---|---|---|---|
| `render.resolution` | The generator's format and extent knobs | project format | (1920, 1080) | Natron's generator extent replaces a resolution field (scope: pure generator with the usual extent knobs) |
| `render.supersampling` | `supersampling` (None, 2x) | None | `none` | M466 - LensFlare Ghost Tracing |

## Flare tab: debug (`Project.flare.debug`)

| realflare field | Our knob | Our default | realflare default | Owner or decision |
|---|---|---|---|---|
| `debug.ghost` | `ghost` | 0 | 0 | M466 - LensFlare Ghost Tracing |
| `debug.ghost_enabled` | `isolateGhost` | off | False | M466 - LensFlare Ghost Tracing |
| `debug.wireframe` | `wireframe` | off | False | M466 - LensFlare Ghost Tracing |

## Ghost tab (`Project.ghost`)

| realflare field | Our knob | Our default | realflare default | Owner or decision |
|---|---|---|---|---|
| `ghost.diffraction.distance` | `ghostDistance` | 2 | 0.05 | M466 - LensFlare Ghost Tracing; sizes are derived physically (user, 2026-11-16), metres like realflare's, with the default tuned |
| `ghost.diffraction.vignette` | `ghostVignette` | 0.1 | 0.1 | M466 - LensFlare Ghost Tracing |
| `ghost.render.resolution` | `ghostResolution` (256 to 4096) | 1024 | 1024 | M466 - LensFlare Ghost Tracing |

## Aperture form (`Project.ghost.aperture`)

Our knobs are the shared aperture group with prefix `ghostAperture` (written `<p>` below). Its defaults are the shared aperture defaults, which equal realflare's, except the ghost's blade count.

| realflare field | Our knob | Our default | realflare default | Owner or decision |
|---|---|---|---|---|
| `aperture.shape.size` | `ghostApertureSize` | (0.75, 0.75) | (0.75, 0.75) | M466 - LensFlare Ghost Tracing |
| `aperture.shape.blades` | `ghostApertureBlades` | 64 | 6 | M466 - LensFlare Ghost Tracing; the ghost default is 64 blades (scope) |
| `aperture.shape.roundness` | `ghostApertureRoundness` | 0 | 0 | M466 - LensFlare Ghost Tracing |
| `aperture.shape.rotation` | `ghostApertureRotation` | 0 | 0 | M466 - LensFlare Ghost Tracing |
| `aperture.shape.softness` | `ghostApertureSoftness` | 0 | 0 | M466 - LensFlare Ghost Tracing |
| `aperture.grating.strength` | `ghostApertureGratingStrength` | 0 | 0 | M466 - LensFlare Ghost Tracing |
| `aperture.grating.density` | `ghostApertureGratingDensity` | 0.5 | 0.5 | M466 - LensFlare Ghost Tracing |
| `aperture.grating.length` | `ghostApertureGratingLength` | 0.5 | 0.5 | M466 - LensFlare Ghost Tracing |
| `aperture.grating.width` | `ghostApertureGratingWidth` | 0.25 | 0.25 | M466 - LensFlare Ghost Tracing |
| `aperture.grating.softness` | `ghostApertureGratingSoftness` | 0 | 0 | M466 - LensFlare Ghost Tracing |
| `aperture.scratches.strength` | `ghostApertureScratchesStrength` | 0 | 0 | M466 - LensFlare Ghost Tracing |
| `aperture.scratches.density` | `ghostApertureScratchesDensity` | 0.5 | 0.5 | M466 - LensFlare Ghost Tracing |
| `aperture.scratches.length` | `ghostApertureScratchesLength` | 0.5 | 0.5 | M466 - LensFlare Ghost Tracing |
| `aperture.scratches.width` | `ghostApertureScratchesWidth` | 0.25 | 0.25 | M466 - LensFlare Ghost Tracing |
| `aperture.scratches.rotation` | `ghostApertureScratchesRotation` | 0 | 0 | M466 - LensFlare Ghost Tracing |
| `aperture.scratches.rotation_variation` | `ghostApertureScratchesRotationVariation` | 0 | 0 | M466 - LensFlare Ghost Tracing |
| `aperture.scratches.softness` | `ghostApertureScratchesSoftness` | 0 | 0 | M466 - LensFlare Ghost Tracing |
| `aperture.scratches.parallax` | `ghostApertureScratchesParallax` | (1, 1) | (1, 1) | M466 - LensFlare Ghost Tracing |
| `aperture.dust.strength` | `ghostApertureDustStrength` | 0 | 0 | M466 - LensFlare Ghost Tracing |
| `aperture.dust.density` | `ghostApertureDustDensity` | 0.5 | 0.5 | M466 - LensFlare Ghost Tracing |
| `aperture.dust.radius` | `ghostApertureDustRadius` | 0.5 | 0.5 | M466 - LensFlare Ghost Tracing |
| `aperture.dust.softness` | `ghostApertureDustSoftness` | 0 | 0 | M466 - LensFlare Ghost Tracing |
| `aperture.dust.parallax` | `ghostApertureDustParallax` | (1, 1) | (1, 1) | M466 - LensFlare Ghost Tracing |
| `aperture.image.strength` | `ghostApertureImageStrength` | 0 | 0 | M466 - LensFlare Ghost Tracing |
| `aperture.image.size` | `ghostApertureImageSize` | (0.75, 0.75) | (0.75, 0.75) | M466 - LensFlare Ghost Tracing |
| `aperture.image.black` | `ghostApertureImageBlack` | 0 | 0 | M466 - LensFlare Ghost Tracing |
| `aperture.image.white` | `ghostApertureImageWhite` | 1 | 1 | M466 - LensFlare Ghost Tracing |
| `aperture.image.file` | The Ghost Aperture input | none | `''` | M466 - LensFlare Ghost Tracing; a node input replaces the file path, so the image is read from any Natron source |

## Starburst (`Project.starburst`)

The starburst has its own aperture form with the same fields as above, under the prefix `starburstAperture`.

| realflare field | Our knob | Our default | realflare default | Owner or decision |
|---|---|---|---|---|
| `starburst.aperture.*` (every field of the aperture form) | `starburstAperture<Name>` (Size, Blades, Roundness, Rotation, Softness, Grating*, Scratches*, Dust*, Image*) and the Starburst Aperture input | same defaults as the ghost aperture form, with 6 blades | same form defaults | Ported: M468 - LensFlare Starburst; the image file becomes the Starburst Aperture input |
| `starburst.diffraction.intensity` | `starburstIntensity` | 5000 | 1 | Ported: M468 - LensFlare Starburst; 0 turns the starburst off; the default is raised because the star carries the light's whole intensity and would otherwise be invisible at light Intensity 1 |
| `starburst.diffraction.blur` | `starburstBlur` | 0 | 0 | Ported: M468 - LensFlare Starburst; a jitter radius in pixels |
| `starburst.diffraction.rotation` | `starburstRotation` | 0 | 0 | Ported: M468 - LensFlare Starburst; degrees, up to 180 |
| `starburst.diffraction.rotation_weight` | `starburstRotationWeight` | 1 | 1 | Ported: M468 - LensFlare Starburst; 0 to 2 |
| `starburst.diffraction.vignetting` | `starburstVignetting` | 1 | 1 | Ported: M468 - LensFlare Starburst |
| `starburst.camera.scale_with_fstop` | `starburstScaleWithFStop` | off | False | Ported: M468 - LensFlare Starburst; off sizes it at f/2.8 |
| `starburst.camera.scale` | `starburstScale` | 1 | 1 | Ported: M468 - LensFlare Starburst |
| `starburst.render.resolution` | `starburstResolution` (choice 256 to 4096) | 1024 | 1024 | Ported: M468 - LensFlare Starburst |
| `starburst.render.samples` | `starburstSamples` | 7 | 7 | Ported: M468 - LensFlare Starburst; 2 to the power of it wavelengths per pixel, up to 12 |
| `starburst.camera.occlusion` | none | - | True | Scope Out: realflare's hidden, unused starburst `occlusion` flag is not ported |

## Diagram (`Project.diagram`)

| realflare field | Our knob | Our default | realflare default | Owner or decision |
|---|---|---|---|---|
| `diagram.raytracing.ghost` | `ghost` (shared with the debug controls) | 0 | 0 | Ported: M469 - LensFlare Layers And Diagram; the diagram draws the ghost the debug `ghost` knob names instead of a second ghost knob (milestone scope) |
| `diagram.raytracing.divisions` | `diagramDivisions` | 8 | 8 | Ported: M469 - LensFlare Layers And Diagram; 2 x divisions + 1 rays across the front surface's height |
| `diagram.render.resolution` | `diagramSize` | (2048, 1024) | (2048, 1024) | Ported: M469 - LensFlare Layers And Diagram; with Output = Diagram the region of definition is this size at the origin |

## Layers and previews

| realflare field | Our knob | Our default | realflare default | Owner or decision |
|---|---|---|---|---|
| `Layer` enum: comp, flare, starburst, starburst_aperture, ghost, ghost_aperture, diagram | `output` choice; layers `flare`, `starburst`, `ghost`, `ghostAperture`, `starburstAperture` | Comp | `comp` | Ported: M469 - LensFlare Layers And Diagram; comp is RGBA, each layer renders only when requested, the diagram is an Output choice only |
| (no realflare field) | GPU ghost path | - | - | M467 - LensFlare GPU Ghosts |
| (no realflare field) | Depth input and lights from USD | - | - | M470 - LensFlare From USD Lights |
| (no realflare field) | Lens browser thumbnails | - | - | M471 - Lens Browser Previews |

## Other decisions that change a value

- Spectral weight (2026-12-03): each sample is weighted by the spectral colour, tint and intensity over the 341 nm span, so brightness does not depend on `wavelengths`; realflare divides by the count instead.
- Ghost screen scale: realflare's fudge factor of 0.8 is not ported (scope Out and the physical-size decision).
