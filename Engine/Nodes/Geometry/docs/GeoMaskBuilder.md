# GeoMaskBuilder

Tolerance: none recorded.

GeoMaskBuilder writes a point mask from 0 to 1, built from layers of 3D noise sampled at each point's position. Use it to break up scattering, colour or deformation with streaks, patches, scales or islands. See [Scattering](Scattering.md) for a whole scattering setup.

## Where it is stored

**Group** and **Group Type** limit which points get a value; points outside keep the attribute as it was. **Attribute** is the float point attribute to write, `mask` by default. A missing attribute is created at 0 first.

## Position

Each point is sampled at `P / Scale - Offset`. **Scale** sets the size of the noise features along each axis; a zero component is treated as a very small one. **Offset** moves the noise in scaled units.

## Noises

**Noise Count** sets how many layers there are. The value starts at 0 and each layer, in order, combines its own value into it with its **Operation**. Each layer has:

- **Enable**: turns the layer off without deleting it. The other layers keep their noise.
- **Noise Type**:
  - **Perlin**: smooth fractal noise over five octaves.
  - **Alligator**: bumps around random points, dark where neighbouring bumps meet, over five octaves.
  - **Worley**: the distance to the nearest random point, in one octave.
- **Operation**: Set, Add, Subtract, Multiply, Divide, Maximum or Minimum. Divide by 0 keeps the value.
- **Scale**: the layer's feature size along each axis, on top of the node's Scale.
- **Roughness**: how strongly each finer octave adds to the one before. Worley ignores it. Rougher Alligator noise is also brighter.
- **Remap**: a ramp from the noise value to the layer's value. Past its first and last points it holds their values.

Each layer samples the noise at a different offset, so two layers of the same type and scale differ.

## Presets

**Preset** replaces the layers with a saved set, as one undo step. Custom is any other set; editing a layer, or the number of layers, selects it. The ten built-in presets are `streaks_0`, `streaks_1`, `scales_0`, `scales_1`, `patches_0`, `patches_1`, `islands_0`, `islands_1`, `spread_0` and `spread_1`.

**Save Preset** stores every layer, disabled ones included so the others keep their noise, as a user preset named **Preset Name**, replacing a user preset of that name. Animated values are stored as they are at the current frame. A built-in name cannot be used. **Delete Preset** removes the selected user preset; built-in presets cannot be deleted. **Reload Presets** reads the user preset file again, for presets saved from another node or session.

User presets live in one file, `GeoMaskBuilderPresets.json` in the user settings folder. It holds an object of named presets, each a list of layers with `noise_type` (0 Perlin, 1 Alligator, 2 Worley), `op` (0 Set to 6 Minimum, in menu order), `scale`, `roughness`, and the ramp's `keys` and `values`. A file that cannot be read leaves only the built-in presets and shows a warning naming it.

## Output

The **Output** section is shared by every mask node:

- **Enable Remap** and **Remap**: a ramp applied to the computed value before it is combined.
- **Operation**: how the value combines with the attribute already on the point, with the same seven choices as the layers.
- **Blend**: how far to move from the existing value towards the combined one; 0 leaves the attribute unchanged.
- **Clamp**: holds the result between 0 and 1.

While the node's panel is open, the 3D viewer shows the mask in false colour.
