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
  `CyclesVolume`, its `Volume` output the material's volume. A
  `cycles_attribute`, `CyclesEmissionGrid`, reads the emission grid. With Use
  Emission Ramp off, the emission strength comes from a `cycles_math`
  multiply, `CyclesEmission`, of Emission Strength and that attribute. With it
  on, the attribute goes through a `cycles_map_range`, `CyclesEmissionRange`,
  into a `cycles_rgb_ramp`, `CyclesEmissionRamp`, whose `Color` is the
  emission colour, and the emission strength is Emission Strength itself.
  With an Emission Color Field named, a `cycles_attribute`,
  `CyclesEmissionColorField`, reads that field instead, its `Color` output is
  the emission colour and the emission strength is Emission Strength itself;
  neither `CyclesEmissionGrid` nor the ramp nodes are written.
- MoonRay (`outputs:moonray:volume`): a `BaseVolume` shader named
  `MoonRayVolume`.
- Storm (`outputs:glslfx:volume`): a shader named `StormVolume` sourced from
  `natronVolume.glslfx`, installed in `Resources/usd/natronLiveTexture`. Its
  density and emission grids are read through `HwFieldReader_float` shaders,
  `StormDensityField` and `StormEmissionField`. With an Emission Color Field
  named, the shader's `emissionField` input reads that field through an
  `HwFieldReader_float3`, `StormEmissionColorField`, instead, and its
  `useEmissionColorField` input is 1.

Colours are in the project working space and are written unchanged. Animated
knobs are written as time samples.

## Controls

The controls follow the principled volume model. Where a renderer cannot honour
a control exactly the node writes the nearest mapping, and the control's tooltip
says what it is.

| Control | Default | Cycles | MoonRay | Storm |
|---|---|---|---|---|
| Density | 1 | `density` | `attenuation_intensity` | scales extinction and scattering |
| Color | 0.5 grey | `color` | `diffuse_color`, Color divided by the extinction colour | luminance only, plus a fill glow of the colour |
| Absorption Color | black | `absorption_color` | `attenuation_color`, the extinction colour | luminance only |
| Anisotropy | 0 | `anisotropy` | `anisotropy` | Henyey-Greenstein phase |
| Emission Strength | 0 | `emission_strength`, times the emission grid with the ramp off | `emission_intensity` | scales the emission |
| Emission Color | white | `emission_color` | `emission_color` | emission colour |
| Use Emission Ramp | off | colour from the ramp | ignored: Emission Color | colour from the ramp |
| Emission Color Ramp | black, red, orange, yellow-white | `rgb_ramp`, 256 evenly spaced colours | ignored | 16 evenly spaced stops |
| Emission Range | 0 to 1 | `map_range` `from_min`, `from_max` | ignored | maps the grid onto the stops |
| Density Grid | `density` | `density_attribute` | always the field bound as `field:density` | the field read |
| Emission Grid | empty | the attribute read | the field bound as `field:emission`, else the density field | the field read |
| Emission Color Field | empty | the attribute whose colour is `emission_color` | ignored: the field bound as `field:emission` | the colour field read |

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

**Anisotropy** sets the direction of scattering, from -1 (back the way the light
came) through 0 (alike in every direction) to 1 (onwards along the light's
path). Every renderer uses a Henyey-Greenstein phase.

**Emission Strength** and **Emission Color** set the light the volume gives off,
scaled per point by the emission grid's values, so a point gives off Emission
Strength x grid x Emission Color.

**Use Emission Ramp** colours the emission by the emission grid's value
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
white. Cycles is given the ramp as a table of 256 colours and Storm as 16, each
interpolated linearly, so a ramp with sharper detail than that is smoothed.
The ramp applies to Cycles and Storm only: MoonRay's maps cannot read a
volume's own grids, so MoonRay keeps Emission Color whatever the ramp says.

**Density Grid** and **Emission Grid** name fields by the name the volume binds
them under, its `field:<name>` relationships, as USDVolume's Field Name. An
empty Emission Grid uses the density grid, so the volume glows where it is
dense. MoonRay reads fixed field names: density from `field:density`, and
emission from `field:emission` when the volume binds one, else from the density
field. The grid names on this node do not change what it reads.

**Emission Color Field** names an RGB (vec3) field holding the emission's
colour and brightness together, such as the emission volume PyroBakeVolume
writes (`emission`). Named, it replaces Emission Grid, Emission Color and the
emission ramp in Cycles and Storm: a point gives off Emission Strength x the
field's colour, so Emission Strength must be above 0 for the volume to glow.
Empty, the default, leaves the emission as the other controls set it. MoonRay
already reads a colour emission field bound as `field:emission`, times
Emission Color and Emission Strength, and is written the same whether this is
set or not.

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
