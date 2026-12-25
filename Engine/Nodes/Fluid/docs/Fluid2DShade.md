# Fluid2DShade

Turns the layers of a Fluid2D into a picture of smoke and fire. The smoke comes from the `density` layer and the fire from the `flame` layer; the result is premultiplied scene-linear RGBA in the colour plane, ready to merge over a background. There is no lighting or self-shadowing: the smoke has one flat colour and the fire glows.

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| Fluid2DShade | transcendental | `kFluid2DShadeTolerance` | `exp` in the smoke's alpha, the emission table's interpolation |

## Inputs

| Input | Used for |
|---|---|
| Source | The fluid to shade. Connect it straight to a Fluid2D, or to anything carrying its `density`, `flame` and `temperature` layers. A layer that is missing reads as 0, as do negative and non-finite values. |

The Source's colour plane is not used. The other layers of Source pass through unchanged.

## Controls

**Smoke.**
- Absorption: how much light the smoke blocks per unit of density. The smoke's alpha is 1 - exp(-density x Absorption), so higher values make thin smoke opaque.
- Scatter Color: the colour of the smoke where it is fully opaque. Thinner smoke shows the same colour times its alpha, so the smoke is premultiplied.

**Fire.** The fire adds Intensity x flame x its colour over the smoke. It is light, so it leaves the alpha alone: a flame with no smoke around it has an alpha of 0 and adds its light to whatever it is merged over.
- Emission Mode: where the fire's colour comes from.
  - Blackbody (the default): the colour of a black body, from Min Temperature to Max Temperature.
  - Ramp: the colour of the Ramp curves.
- Color Source: the layer that picks the fire's colour.
  - Flame (the default): strong flame is hotter. This works whatever units the simulation's temperature is in.
  - Temperature: hot fluid is hotter, whatever is burning, so the colour follows the heat as it rises and cools.
  How bright the fire is always follows the flame layer.
- Color Source Low and Color Source High: the values of the colour source that map to the start and end of the colour, Min Temperature and Max Temperature, or the left and right of the Ramp. Values beyond them hold the colour at either end. The default High, 0.35, is just under the flame of a full unit of fuel burning at Fluid2D's default Burn Rate and one substep (more substeps only raise the flame), so a default fire reaches the hottest colour. With Color Source set to Temperature, set them to the range of temperatures the simulation reaches.
- Min Temperature and Max Temperature: the black body temperatures, in kelvin, of the faintest and the strongest fire. Around 1000 K glows a deep red, 1500 K orange-red, 3000 K orange-yellow, and 6500 K close to white.
- Physical: off (the default), every temperature glows with the same luminance, so Intensity alone sets how bright the fire is, however hot. On, cooler temperatures are as much dimmer than Max Temperature as a real black body is, which is many times dimmer, and Max Temperature glows at Intensity.
- Ramp: the fire's colour against the colour source, one curve each for red, green and blue, in the working space. The default runs from a dull red through orange to a pale yellow.
- Intensity: multiplies the fire's light.

## Colour

The black body's colour is Planck's law summed against the CIE 1931 2 degree observer, converted from CIE XYZ into the project's working space: through its matrix when the working space has one, otherwise through the project's OCIO config. A black body cooler than the working space's gamut can show has components below 0; they are raised to 0 so the fire never takes light away from the smoke.

## GPU

The node runs on the GPU when it is available, reading the same layers. The emission table is built once per render on the CPU and handed to the GPU, so the two agree to within a small tolerance.

## Tips

- In Fluid2D, choose a Fuel Channel so the simulation makes flame, then connect Fluid2DShade straight after it.
- Raise Absorption for thick, dark smoke; lower Scatter Color to darken it without making it more opaque.
- For a fire that is white-hot at its core, raise Max Temperature; for embers, lower it.
- Turn Physical on for the strong falloff of a real fire, then raise Intensity to bring the core back up.
