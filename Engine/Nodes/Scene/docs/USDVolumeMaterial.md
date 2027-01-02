# USDVolumeMaterial

Authors a material for volumes, as a scene source with no scene input. The
material prim is at Prim Path, which follows the node's script name
(`/Smoke` for a node named Smoke) until it is set by hand. The material has a
volume output for each renderer and no surface output, so a renderer drawing a
mesh, curve or other non-volume prim bound to it ignores it.

To use the material, connect the node to the Material input of a
USDAssignMaterial whose Prim Pattern matches a volume, for example one made by
a USDVolume. The assign node binds the volume to the material with
`material:binding`.

Under the material the node authors one shader network per renderer, each
connected to the material's volume output for that renderer's render context:

- Cycles (`outputs:cycles:volume`): a `cycles_principled_volume` shader named
  `CyclesVolume`, its `Volume` output the material's volume. In the Grid and
  Ramp emission modes a `cycles_attribute`, `CyclesEmissionGrid`, reads the
  emission grid. In the Grid mode the emission strength comes from a
  `cycles_math` multiply, `CyclesEmission`, of Emission Strength and that
  attribute. In the Ramp mode the attribute goes through a `cycles_map_range`, `CyclesEmissionRange`,
  into a `cycles_rgb_ramp`, `CyclesEmissionRamp`, whose `Color` is the
  emission colour, and the emission strength is Emission Strength itself.
  With an Emission Color Field named, a `cycles_attribute`,
  `CyclesEmissionColorField`, reads that field instead, its `Color` output is
  the emission colour and the emission strength is Emission Strength itself;
  neither `CyclesEmissionGrid` nor the ramp nodes are written.
  In the Blackbody mode a `cycles_attribute`, `CyclesTemperature`, reads the
  Temperature Field; with Normalize on a `cycles_map_range`, `CyclesKelvin`,
  maps it from 0 to 1 onto Kelvin Min to Kelvin Max, and a `cycles_clamp`,
  `CyclesKelvinClamp`, of type `range` clamps the kelvin to Kelvin Min to
  Kelvin Max whether Normalize is on or not. The kelvin goes into a
  `cycles_blackbody`, `CyclesBlackbody`, whose `Color` is the emission colour,
  and through a chain of `cycles_math` nodes (`CyclesKelvinFloor`,
  `CyclesInverseKelvin`, `CyclesLuminanceSlope`,
  `CyclesLuminanceInverseTerms`, `CyclesLogKelvin`,
  `CyclesLuminanceExponent`, `CyclesLuminance`) giving the blackbody's
  luminance, which `CyclesEmission` multiplies by Intensity for the emission
  strength.
  With a Second Emission Field or a Scatter Emission Field named, the
  emissions are summed as colours: the primary emission's colour and strength
  go into a `cycles_vector_math` scale, `CyclesPrimaryEmission`, instead of the
  volume's inputs. A `cycles_attribute`, `CyclesSecondEmissionGrid`, reads the
  second field; in the Color mode a scale, `CyclesSecondEmission`, multiplies
  Second Emission Color x Second Emission Strength by it, and in the Ramp mode
  a `cycles_map_range`, `CyclesSecondEmissionRange`, and a `cycles_rgb_ramp`,
  `CyclesSecondEmissionRamp`, give the colour that `CyclesSecondEmission`
  scales by Second Emission Strength. A `cycles_attribute`,
  `CyclesScatterEmissionGrid`, reads the scatter field and a scale,
  `CyclesScatterEmission`, multiplies Scatter Emission Color x Scatter Emission
  Strength by it. `cycles_vector_math` adds, `CyclesEmissionSum` and
  `CyclesEmissionTotal`, sum the terms into `emission_color`, with
  `emission_strength` 1.
- MoonRay (`outputs:moonray:volume`): a `BaseVolume` shader named
  `MoonRayVolume`. In the Ramp mode, and with a Second Emission Field or a
  Scatter Emission Field named, each emission is a map: an `OpenVdbMap` reads its grid
  (`MoonRayEmissionGrid`, `MoonRaySecondEmissionGrid`,
  `MoonRayScatterEmissionGrid`) through an `RgbToFloatMap`, a `RampMap`
  (`MoonRayEmissionRamp`, `MoonRaySecondEmissionRamp`) colours it in the Ramp
  modes, and an `OpMap` multiply (`MoonRayPrimaryEmission`,
  `MoonRaySecondEmission`, `MoonRayScatterEmission`) scales it by its colour
  and strength. `OpMap` adds, `MoonRayEmissionSum` and the last one,
  `MoonRayEmission`, sum them into `emission_color`, with `emission_intensity`
  1; a single emission has black added by `MoonRayEmission`.
- Storm (`outputs:glslfx:volume`): a shader named `StormVolume` sourced from
  `natronVolume.glslfx`, installed in `Resources/usd/natronLiveTexture`. Its
  density and emission grids are read through `HwFieldReader_float` shaders,
  `StormDensityField` and `StormEmissionField`. With an Emission Color Field
  named, the shader's `emissionField` input reads that field through an
  `HwFieldReader_float3`, `StormEmissionColorField`, instead, and its
  `useEmissionColorField` input is 1. In the Ramp mode its `useEmissionRamp`
  input is 1. In the Blackbody mode `StormEmissionField` reads the Temperature
  Field, `useBlackbody` is 1, `blackbodyNormalize` is 1 or 0 as Normalize,
  `kelvinMin` and `kelvinMax` are Kelvin Min and Kelvin Max, the shader
  clamping the temperature to them, and
  `emissionStrength` is Intensity. The second and scatter emissions are read
  through `HwFieldReader_float` shaders, `StormSecondEmissionGrid` and
  `StormScatterEmissionGrid`, into the `secondEmissionField` and
  `scatterEmissionField` inputs, and the shader adds them to the primary
  emission. With a field empty its reader reads the density grid and its
  strength input, `secondEmissionStrength` or `scatterEmissionStrength`, is 0.
  In the Ramp mode of the second emission `useSecondEmissionRamp` is 1,
  `secondEmissionRangeMin` and `secondEmissionRangeMax` are Second Emission
  Range and `secondEmissionRamp0` to `secondEmissionRamp15` are its stops.

Colours are in the project working space and are written unchanged. Animated
knobs are written as time samples.

## Controls

The controls follow the principled volume model. Where a renderer cannot honour
a control exactly the node writes the nearest mapping, and the control's tooltip
says what it is.

| Control | Default | Cycles | MoonRay | Storm | Natron Utility |
|---|---|---|---|---|---|
| Density | 1 | `density` | `attenuation_intensity` | scales extinction and scattering | honoured |
| Color | 0.5 grey | `color` | `diffuse_color`, Color divided by the extinction colour | luminance only, plus a fill glow of the colour | honoured, the albedo in every channel |
| Absorption Color | black | `absorption_color` | `attenuation_color`, the extinction colour | luminance only | honoured, per channel |
| Anisotropy | 0 | `anisotropy` | `anisotropy` | Henyey-Greenstein phase | honoured, clamped to -0.99 to 0.99 |
| Emission Mode | Grid | Grid: grid x Emission Color; Ramp: colour from the ramp; Blackbody: `blackbody` | Grid: Emission Color; Ramp: `RampMap` of the emission grid into `emission_color`; Blackbody: `RampMap` of the Planck colour into `emission_color` | as Cycles, Blackbody by the Planck function | Grid and Ramp honoured; Blackbody ignored |
| Emission Strength | 0 | `emission_strength`, times the emission grid in the Grid mode | `emission_intensity` | scales the emission | honoured |
| Emission Color | white | `emission_color` | `emission_color` | emission colour | honoured; not read in the Ramp mode |
| Emission Color Ramp | black, red, orange, yellow-white | `rgb_ramp`, 256 evenly spaced colours | `RampMap`, 20 evenly spaced colours | 16 evenly spaced stops | honoured, as Storm's 16 stops |
| Emission Range | 0 to 1 | `map_range` `from_min`, `from_max` | the `RampMap` positions | maps the grid onto the stops | honoured |
| Density Grid | `density` | `density_attribute` | always the field bound as `field:density` | the field read | honoured |
| Emission Grid | empty | the attribute read | the field bound as `field:emission`, else the density field | the field read | honoured |
| Emission Color Field | empty | the attribute whose colour is `emission_color` | ignored: the field bound as `field:emission` | the colour field read | ignored |
| Temperature Field | `temperature` | the attribute read in the Blackbody mode | `OpenVdbMap` `grid_name` | the field read in the Blackbody mode | ignored |
| Kelvin Min | 0 | `map_range` `to_min`, `clamp` `min` | the ramp's first colour | the kelvin of 0, a clamp bound | ignored |
| Kelvin Max | 3000 | `map_range` `to_max`, `clamp` `max` | the ramp's last colour | the kelvin of 1, a clamp bound | ignored |
| Intensity | 1 | times the blackbody's luminance | `emission_intensity` | scales the blackbody's light | ignored |
| Normalize | on | writes or leaves out `CyclesKelvin` | the ramp's positions, 0 to 1 or kelvin | `blackbodyNormalize` | ignored |
| Second Emission Field | empty | the attribute read | `OpenVdbMap` `grid_name` | the field read | ignored |
| Second Emission Mode | Color | Color: grid x Second Emission Color; Ramp: colour from the ramp | as Cycles, the ramp a `RampMap` | as Cycles | ignored |
| Second Emission Color | white | the colour scaled by the grid | the `OpMap` factor | the colour scaled by the grid | ignored |
| Second Emission Color Ramp | black, red, orange, yellow-white | `rgb_ramp`, 256 evenly spaced colours | `RampMap`, 20 evenly spaced colours | 16 evenly spaced stops | ignored |
| Second Emission Range | 0 to 1 | `map_range` `from_min`, `from_max` | the `RampMap` positions | maps the grid onto the stops | ignored |
| Second Emission Strength | 1 | scales the second emission | scales the second emission | `secondEmissionStrength` | ignored |
| Scatter Emission Field | empty | the attribute read | `OpenVdbMap` `grid_name` | the field read | ignored |
| Scatter Emission Color | orange (1, 0.45, 0.15) | the colour scaled by the grid | the `OpMap` factor | `scatterEmissionColor` | ignored |
| Scatter Emission Strength | 1 | scales the scatter emission | scales the scatter emission | `scatterEmissionStrength` | ignored |

Natron Utility reads the Storm shader's inputs. It honours Density, Color,
Absorption Color, Anisotropy, the Grid and Ramp emission modes with Emission
Strength, Emission Color, Emission Color Ramp and Emission Range, and the
Density Grid and Emission Grid, on the CPU and the GPU. It does not compute a
blackbody colour, does not read an Emission Color Field, and adds no second or
scatter emission, so those controls change nothing in its render. Storm's fill
glow of Color is not added either: in the Ray Render Mode Utility lights the
volume, so its colour comes from the light it scatters. In Raster it is unlit,
showing only its darkening and emission (see USDRender).

**Density** multiplies the density grid's values: 0 leaves only the emission.

**Color** is the albedo, the colour of the light the volume scatters.

**Absorption Color** is the colour the volume lets through where it absorbs
rather than scatters. Black, the default, absorbs every channel alike. The
extinction per channel is

    Density x (Color + (1 - Color)(1 - sqrt(Absorption Color)))

Cycles computes this itself from its inputs. MoonRay is given the bracket as
its `attenuation_color` and Density as its `attenuation_intensity`. Its
scattering is the extinction times `diffuse_color`, so the node writes Color
divided by the extinction colour there, giving the same scattering as Cycles.

Natron Utility honours it, on the CPU and the GPU. With a non-zero Absorption
Color each channel's transmittance is exp(-extinction x length), so the surface
behind the volume and the light the volume is lit through, shadows included, take
its tint, and the scattering keeps Color x Density. The alpha is the channels'
mean. Black keeps the grey path exactly.

**Anisotropy** sets the direction of scattering, from -1 (back the way the light
came) through 0 (alike in every direction) to 1 (onwards along the light's
path). Every renderer uses a Henyey-Greenstein phase. Natron Utility honours
it too, on the CPU and the GPU, clamping it to between -0.99 and 0.99; at 0 it
scatters alike in every direction, as before.

**Emission Mode** picks what the light the volume gives off is made of: Grid,
the default, Ramp or Blackbody.

**Emission Strength** and **Emission Color** set the light the volume gives off
in the Grid mode, scaled per point by the emission grid's values, so a point
gives off Emission Strength x grid x Emission Color.

The **Ramp** mode colours the emission by the emission grid's value
instead of with the flat Emission Color, as a fire's colour follows its
temperature. Emission Range maps the grid's values onto the ramp: its first
value takes the colour at the ramp's left end, its second the colour at the
right end, and values past either end the colour at that end. The ramp's
colour carries the brightness as well as the hue, so a point gives off
Emission Strength x ramp colour: where the grid is at the start of the range
the default ramp's black gives off nothing, and the hottest points are the
brightest without the grid scaling them a second time. **Emission Color Ramp** has one curve per
channel over 0 to 1, with the ramp's colours drawn behind them; its default
runs from black through dark red, orange and yellow-orange to a yellowish
white. Cycles is given the ramp as a table of 256 colours, MoonRay as 20 and
Storm as 16, each interpolated linearly, so a ramp with sharper detail than
that is smoothed.

Natron Utility honours the ramp and the range, on the CPU and the GPU, with
Storm's 16 stops: a point gives off Emission Strength x the ramp's colour at
the grid's value, interpolated linearly between the stops, and Emission Color
is not read. Where the ramp is not black at a grid value of 0 the volume also
glows where the grid is empty. A volume with no material bound takes the
default ramp, as Storm does.

**Density Grid** and **Emission Grid** name fields by the name the volume binds
them under, its `field:<name>` relationships, as USDVolume's Field Name. An
empty Emission Grid uses the density grid, so the volume glows where it is
dense. MoonRay reads fixed field names: density from `field:density`, and
emission from `field:emission` when the volume binds one, else from the density
field; the Blackbody mode binds its own emission field. The grid names on this node do not change what it reads.

**Emission Color Field** names an RGB (vec3) field holding the emission's
colour and brightness together. Named, in the Grid and Ramp modes it replaces Emission
Grid, Emission Color and the emission ramp in Cycles and Storm: a point gives off Emission Strength x the
field's colour, so Emission Strength must be above 0 for the volume to glow.
Empty, the default, leaves the emission as the other controls set it. MoonRay
already reads a colour emission field bound as `field:emission`, times
Emission Color and Emission Strength, and is written the same whether this is
set or not.

The **Blackbody** mode gives off the light of a blackbody at the temperature
the **Temperature Field** holds, as a flame glows dull red when cool and
white when hot. With **Normalize** on, the default, the field runs from 0 to
1, as the pyro solver writes its temperature: 0 is **Kelvin Min** and 1 is
**Kelvin Max**, and values between map linearly. With it off, the field is
read in kelvin as it is. Either way, temperatures outside Kelvin Min to
Kelvin Max clamp to the nearer end in every renderer, as MoonRay's Planck
table covers only that span: a field in kelvin hotter than the default Kelvin
Max of 3000 needs it raised. The light's luminance is relative to a 2000 K
blackbody's, so **Intensity** 1 makes 2000 K give off a luminance of 1; a
blackbody at 3000 K is about 65 times as bright, at 6500 K about 6600 times.
Storm integrates the Planck spectrum against the CIE 1931 colour matching
functions from 380 nm to 780 nm in 10 nm steps. Cycles colours the light with
its own blackbody node and gives it the same luminance through a fit within 3%
of the spectrum's from 500 K to 12000 K. Below 800 K and above 12000 K Cycles'
colour stops changing while Storm's keeps following the spectrum. A Blackbody
with an empty Temperature Field gives off no light in any renderer, and the
node warns. Emission Color Field is ignored in this mode.

MoonRay's maps read the volume's temperature grid directly: an `OpenVdbMap`
named `MoonRayTemperature` samples the grid called Temperature Field in the
file of the volume the material is bound to, `RgbToFloatMap` takes its value,
and a `RampMap` named `MoonRayBlackbody` turns that into the Planck colour,
brightness included, for `emission_color`, with Intensity as
`emission_intensity`. The ramp holds the colour at 20 evenly spaced
temperatures from Kelvin Min to Kelvin Max, interpolated linearly. With
Normalize on its positions run from 0 to 1; with it off they are the
temperatures themselves, coolest first, so a field below Kelvin Min or above
Kelvin Max takes the colour at that end.

**Second Emission Field** names a second grid whose light is added to the
primary emission's, for example a flame grid glowing in one colour beside a
blackbody. In the **Second Emission Mode** Color, the default, a point gives
off Second Emission Strength x grid x **Second Emission Color**. In the Ramp
mode **Second Emission Range** maps the grid onto the **Second Emission Color
Ramp** as Emission Range maps the emission grid onto its ramp, and a point
gives off **Second Emission Strength** x ramp colour.

**Scatter Emission Field** names a grid whose value scales a glow of **Scatter
Emission Color** x **Scatter Emission Strength**, added to the other
emissions. A blurred copy of a fire's grid, spreading past the flames, gives
the glow of light scattered by the smoke around them.

An empty field, the default, adds nothing and warns of nothing. Named, the
field is read like the other grids, and an assign whose volume lacks it
warns. In MoonRay, with either field named, every emission, the primary one
included, is read through maps as above, so the primary emission's Ramp mode
and Emission Color Field apply to MoonRay too while a second or scatter
emission is on.

MoonRay's `BaseVolume` multiplies
`emission_color` by the field bound as `field:emission` and gives off nothing
where the volume has none, and it reads every field from one file. So that the
blackbody glows on any volume, a MoonRay render binds a vec3 grid that is one
wherever any of the volume's grids is active and zero elsewhere, so nothing
outside the volume glows, as `field:emission` of each volume with a
Blackbody material or a second or scatter emission, in place of any emission field the volume binds. A volume
made in the graph carries that grid, named `__natronMoonRayOnes`, in the file it
is served from. For a volume read from `.vdb` files the render writes one file
holding the volume's grids and the grid of ones to the geometry cache, once per
file and frame, and reads every field from it. No field of the scene binds the
grid, so Storm and Cycles never see it. USDWrite references a served volume's
file in the cache as it is; with Export Live Textures on it copies the file
beside the layer, without the grid.

## Storm

Storm's volume shader has one extinction and one scattering value for all
channels. The node gives it the luminance of the extinction colour and of
Color, so shadows through the volume stay grey and its in-scatter from lights is
uncoloured. So that the viewer still shows the hue, Storm adds a soft fill glow
of 0.25 x Density x the density grid x Color to the emission. The viewer's look
is a preview, and Cycles and MoonRay are the reference for colour.

A volume bound to no material is drawn by Storm with a light grey smoke look of
Natron's own, which only the viewer has. When the volume also has a scalar
field named `emission`, `flame`, `flames` or `fire` (first found
in that order, ignoring case, never the field read as density nor a level set)
it glows by that field at strength 1 through the default Emission Color Ramp,
so a fire shows as fire. A `temperature` or `heat` field never glows by default.

Tolerance: none recorded.
