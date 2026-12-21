# ImageWrangle

Tolerance: GPU against CPU only. The bounds the tests hold are in the last section.

ImageWrangle runs a short program, the snippet, over the image on its Source input. The snippet runs once for each pixel. It reads and writes the pixel's layers by name, and it can read the Source and up to three more inputs at other positions with `sample()`.

Many pixels run at once, so a snippet only ever sees the pixel it is running for. To look at the pixels around it, use `sample()`.

The output has the format and the region of definition of Source. With nothing connected to Source, the output is transparent black.

## Inputs

- **Source** is the image the snippet reads and changes. In the snippet it is input 0.
- **Input 1**, **Input 2** and **Input 3** are optional images the snippet can read but not change. They are read with `@opinput1_name` and `sample(1, ...)`. A layer an input lacks reads as zero.
- **Mask** limits where the snippet's result applies.

## Parameters

- **Snippet** holds the program. An empty snippet passes Source through unchanged.
- **Create Parameters** adds a user parameter for every name the snippet reads with a `ch` function that the node lacks: a float for `ch` and `chf`, an integer for `chi`, a three-value float for `chv`, a string for `chs` and a curve for `chramp`. Parameters that already exist are left alone, so pressing it twice adds nothing the second time.
- **Sample Radius** is how far from the pixel `sample()` may read, along each axis, in full-resolution pixels. It defaults to 0. See [Reading other pixels](#reading-other-pixels).
- **Filter** is the filter `sample()` uses when a call does not name one. The controls that go with the filter show when it needs them.
- **Edge Mode** is what the node reads outside the Source's region of definition. Input follows the edge mode of the Source, Black reads black and transparent, and Stretch repeats the nearest edge pixel.
- **Mask**, **Mask Invert** and **Mix** blend the snippet's result with Source.

The snippet compiles when it changes, not on every frame. A compile error stops the render and shows on the node with its line and column, for example `line 2, column 9:` followed by the reason. A snippet that compiles clears the error.

A snippet that reads `@Frame` or `@Time` renders anew on every frame.

## The language

A snippet is a list of statements in a C-like syntax, run once per pixel.

- **Types:** `int`, `float`, `vector2`, `vector`, `vector4`, `matrix3`, `matrix` (4x4) and `string`, plus arrays of each, declared `float weights[]`.
- **Statements:** declarations, `=` and the compound assignments, `++` and `--`, `if`/`else`, `for`, `foreach`, `while`, `do`/`while`, `break`, `continue`, `return` and `{ }` blocks.
- **Functions:** a snippet can define its own at the top level, `float twice(float x) { return 2 * x; }`. Arguments are passed by reference unless declared `const`. Recursion is an error.
- **Expressions:** the C operators with C precedence, and `?:`.
  - Swizzles: `.x .y .z .w`, `.r .g .b .a`, and combinations such as `.xyz`.
  - Indexing a vector or an array: `v[i]`.
  - Brace literals: `{1, 2, 3}`.
  - Casts written as calls: `vector(x)`, `int(f)`.
- **Conversions:**
  - An int converts to a float, and a float converts to an int by truncating.
  - A scalar converts to any vector by filling every component.
  - A scalar converts to a matrix as a scaled identity.
  - Arithmetic between a scalar and a vector or matrix works componentwise.
  - `vector * matrix` transforms a row vector. A vector times a 4x4 matrix is transformed as a point.

## Layers

`@name` is the layer `name` of the pixel being run. Every layer holds one to four channels. Its type follows the channel count: a float for one channel, then `vector2`, `vector` and `vector4`.

- **Colour names** are always the channels of the Source's colour layer.

  | Name | Type | Channels |
  |---|---|---|
  | `@rgba` | `vector4` | red, green, blue, alpha |
  | `@rgb` and `@Cd` | `vector` | red, green, blue |
  | `@alpha` | `float` | alpha |
  | `@xy` | `vector2` | the two channels of a colour layer that holds only two |

- **Other names** are the layer of that name. A name matches the layer's name exactly first. If none does, it matches a layer whose name has every character that a name cannot hold read as `_`, so the layer `my-layer` is `@my_layer`. If two layers match that way, the node shows an error such as `'my_layer' could be the layer 'my-layer' or 'my layer'`.
- **Missing layers and channels** read as zero.
- **Writing a layer** that the Source lacks creates it. A new layer is a float. Put a type prefix before the `@` for another type: `f@` float, `u@` vector2, `v@` vector, `p@` vector4. Writing a layer that exists keeps its channels, and the snippet's value has to be of that layer's type.
- **Channels that are not written** keep the Source's values.
- **More than four channels:** a layer with more than four channels cannot be read. The node shows `the layer 'name' has 5 channels, and the kernel reads layers of one to four`.
- **Other inputs:** `@opinput1_name` reads the same pixel of input 1, and so on up to input 3. These reads cannot be written.

### Writing colour

The output has the colour channels of the Source, plus any the snippet writes.

- Writing `@rgba` writes alpha. On an RGB image, `@rgba *= 2;` gives an RGBA image whose alpha is 0, because the missing alpha reads as zero and twice zero is zero. To change colour only, write `@Cd` or `@rgb`, which leave alpha alone: `@Cd *= 2;`.
- Writing `@alpha` on an RGB image also gives an RGBA image.

### Colour names that share channels

`@rgba`, `@rgb`, `@Cd` and `@xy` all start at red, and `@alpha` is the channel `@rgba` ends with. Two names that share a channel cannot be used together when either one is written. Reading both is fine. For example, `@rgba *= 2;` followed by `@alpha = 1;` is an error. The node shows a message that names the two names, `share channels, so they cannot both be used when one is written; use only one of them`. Use `@Cd` and `@alpha` instead, which share nothing:

```
@Cd *= 2;
@alpha = 1;
```

`@xy` can be written only when the colour layer holds just two channels. On any other image the node shows `'@xy' cannot be written: the color layer has other channels; write @rgba instead`.

## Pixel variables

All of these are read-only. Positions are in full-resolution pixels whatever the proxy scale, so a proxy render and a full one agree.

- `@P` is the centre of the pixel, a `vector` with z 0.
- `@ix` and `@iy` are the pixel's whole-number position, as ints.
- `@res` is the size of the full-resolution format, a `vector2`.
- `@Frame` is the frame being rendered, and `@Time` is that frame in seconds at the project frame rate.

These names hide a layer of the same name. `sample()` still reads that layer.

## Reading other pixels

`sample()` returns a `vector4`: the colour of an input at any position.

- `sample(input, P)` reads the colour, `rgba`, of the input.
- `sample(input, P, "filter")` reads it with the named filter.
- `sample(input, "layer", P)` reads a layer by name.
- `sample(input, "layer", P, "filter")` does both.

The input, the layer and the filter must be written out in the snippet. `P` is a `vector` in full-resolution pixels, where a pixel's centre is at its whole number plus a half, so `sample(0, @P)` is the pixel itself. The layer's first channels come back in order, and the channels it lacks are zero. A layer of one channel is in `.x`.

The filter names are `impulse`, `box`, `bilinear`, `cubic`, `keys`, `simon`, `rifman`, `mitchell`, `parzen`, `notch`, `lanczos2`, `lanczos3`, `lanczos4`, `sinc`, `blackmanHarris`, `gaussian` and `bicubic`. A name that is not in the list is an error that lists them. An input that does not exist is an error too.

### Sample Radius

Sample Radius is how far from the pixel `sample()` may read, along each axis. Set it to the largest offset the snippet uses.

- **Inside the radius,** `sample()` reads the position with the filter.
- **Beyond the radius,** `sample()` reads as if the position were outside the image, and the edge mode decides. Under Black the result is black and transparent. Under Stretch the position moves to the nearest one within the radius.
- **At 0,** `sample()` reaches the pixel itself and nothing else, and it reads that pixel unfiltered. Any other position follows the edge mode as above. Raise the radius before sampling at an offset.
- **A larger radius** makes the node render more of its inputs, so keep it as small as the snippet allows.

The radius is a limit for each pixel, so the result does not change with how the frame is cut into tiles.

## Parameter functions

These read the node's user parameters at the frame being rendered, so animating a parameter animates the result. The name must be written out in the snippet, and it is checked when the snippet compiles. A name the node lacks is a compile error that names it.

- `ch("name")` and `chf("name")` read a number as a float.
- `chi("name")` reads a number as an int.
- `chv("name")` reads up to three components as a vector. Missing components are zero.
- `chs("name")` reads a string parameter.
- `chramp("name", x)` evaluates a curve parameter at `x`.

Integer, float, colour, checkbox and choice parameters are numbers.

## Language functions

- **Maths:**
  - trigonometry: `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`;
  - powers and logarithms: `sqrt`, `pow`, `exp`, `log`, `log10`;
  - rounding: `floor`, `ceil`, `round`, `trunc`, `frac`;
  - other: `abs`, `sign`, `min`, `max`, `clamp`, `degrees`, `radians`.
- **Remapping:** `lerp`, `fit`, `efit`, `fit01`, `fit10`, `fit11` and `smooth`.
- **Vectors:** `dot`, `cross`, `length`, `length2`, `distance`, `distance2`, `normalize` and `getcomp`.
- **Matrices and rotations:**
  - `ident`, `invert`, `transpose` and `determinant`;
  - `quaternion`, `qmultiply` and `qrotate`.
- **Random values:** `rand` and `noise`, which return a float or a vector depending on what the context expects. `noise` is in [0, 1]. The other noise functions are listed under [Noise functions](#noise-functions).
- **Strings:**
  - `strlen`, `concat`, `sprintf`, `startswith`, `endswith`;
  - conversions: `atoi`, `atof`, `itoa`.
- **Arrays:**
  - `array`, `len`, `resize`, `push`, `append` and `set`.

## Noise functions

These are four-dimensional noises. The position `p` can be a float, a `vector2`, a `vector` or a `vector4`. Components it lacks are 0, so `pnoise(@P)` samples the slice w = 0. The fourth component is never filled in for you. To animate a noise through its fourth dimension, pass it yourself.

One unit of `p` is one lattice cell, so scale the position to change the size of the features: `@P * 0.04` has features a quarter the size of `@P * 0.01`. Because `@P` is in pixels, a scale well below 1 is what gives features of a useful size.

Each function except `curlnoise` returns a float or a vector, depending on what the context expects, the way `noise` does. A vector result is three separate noise fields, one for each component. Its first component is the float result. The same position always gives the same value.

- **`float pnoise(p)`** is Perlin noise, in [-1, 1].
- **`float xnoise(p)`** is simplex noise, in [-1, 1]. Its features are rounder and less aligned to the axes than Perlin noise.
- **`float valuenoise(p)`** is value noise, in [-1, 1]. It blends random values set at the lattice points and looks blockier than Perlin noise.
- **`float wnoise(p)`** is cellular (Worley) noise: the distance from `p` to the nearest of a set of random feature points, one per cell, in [0, 1]. It is 0 at a feature point.
- **`float onoise(p[, octaves, lacunarity, gain])`** is fractal Perlin noise (fBm), in [-1, 1]. It sums `octaves` layers of Perlin noise. Each layer has `lacunarity` times the frequency of the one before it and `gain` times its strength. The defaults are 4 octaves, a lacunarity of 2 and a gain of 0.5. `octaves` is an int from 1 to 16, and other values are clamped. With one octave, `onoise` equals `pnoise`.
- **`float anoise(p[, octaves, lacunarity, gain])`** is turbulence, in [0, 1]. It is the same sum as `onoise`, but over the absolute value of each layer, which gives sharp creases where the noise crosses zero. The defaults are the same as for `onoise`. With one octave, `anoise` is the absolute value of `pnoise`.
- **`float fullnoise(p[, type, seed, fractal, octaves, lacunarity, gain, weightedstrength, metric, output, jitter, smoothness, warp, warpamount, warpfrequency])`** is the noise of the Noise generator, with every one of its controls, in [-1, 1]. The menus are ints:
  - `type`: 0 Perlin, 1 simplex, 2 value, 3 cellular, 4 white.
  - `fractal`: 0 none, 1 fBm, 2 turbulence, 3 ridged, 4 hybrid.
  - `metric` (cellular): 0 Euclidean, 1 Manhattan, 2 Chebyshev.
  - `output` (cellular): 0 F1, 1 F2, 2 F2 - F1, 3 cell value, 4 distance to edge, 5 smooth F1, whose width is `smoothness`.
  - `warp`: 0 none, 1 Perlin, 2 simplex. The warp moves `p` by up to `warpamount` cells, with a field `warpfrequency` times the noise's frequency.

  `seed` picks a different pattern for each value. `weightedstrength`, from 0 to 1, lets a low octave damp the next. `jitter`, from 0 to 1, is how far cellular feature points stray from their cell centres. The defaults are those of the Noise generator: Perlin, seed 0, fBm, 4 octaves, a lacunarity of 2, a gain of 0.5, a weighted strength of 0, Euclidean F1, a jitter of 1, a smoothness of 0.1 and no warp, with a warp amount of 0.5 and a warp frequency of 1. Out-of-range menus and octaves are clamped. Each argument can differ per pixel.
- **`vector curlnoise(p[, octaves, lacunarity, gain])`** is curl noise, the curl of three fractal Perlin fields over x, y and z. The w component of `p` selects the slice but is not differentiated. The result has no divergence. With one octave, each component is within about [-4, 4], and more octaves keep about the same scale. The defaults are the same as for `onoise`.

```
float perlin = pnoise(@P * 0.02);
float fractal = onoise(@P * 0.01, 6, 2.0, 0.55);
float cells = wnoise(@P * 0.03);
float mixed = fullnoise(@P * 0.04, 3, 0, 0, 1, 2, 0.5, 0, 0, 2);
vector flow = curlnoise(set(@P.x * 0.01, @P.y * 0.01, 0, @Time));
@Cd += 0.1 * set(perlin, fractal, cells) + 0.05 * flow + mixed * 0.1;
```

## Running on the CPU or the GPU

When a GPU is in use, the snippet runs on it where it can, and gives the CPU's pixels to within the bounds in the last section. Where it cannot, it runs on the CPU, and the node shows an information message that starts `Ran on the CPU:` and says why. The message goes away when the snippet changes so that it runs on the GPU again.

- **A function with no GPU form.** `chramp` is the one an artist is likely to meet: the message is `Ran on the CPU: chramp() has no GPU form`. Strings and arrays also stay on the CPU.
- **More than 12 layers.** A snippet that reads more than 12 layers shows `Ran on the CPU: it reads more than 12 layers`.
- **A rejection by the GPU's compiler.** The first render that meets it shows `Ran on the CPU: the GPU compiler rejected the snippet`. Every later render goes straight to the CPU without asking the compiler again.
- **A loop that runs too long.** A loop that goes round about 4000 times or more for one pixel can be more than the GPU is allowed. The render then runs on the CPU and shows `Ran on the CPU: the snippet loops too many times per pixel for the GPU`. The same frame, rendered again as it was, goes straight to the CPU. A different frame, whose loops may be shorter, tries the GPU again. Any change to the snippet, a parameter or an input does the same. The box blur in the examples goes round 25 times.

## Examples

Scale the colour by a parameter and leave alpha alone. Press Create Parameters to add `gain`:

```
@Cd *= ch("gain");
```

A box blur, five pixels wide and high. Set Sample Radius to 2. The `"impulse"` filter reads each pixel as it is:

```
vector4 total = 0;
for (int j = -2; j <= 2; ++j) {
    for (int i = -2; i <= 2; ++i) {
        total += sample(0, @P + set(i, j, 0), "impulse");
    }
}
@rgba = total / 25.0;
```

Move the image ten pixels to the right. Set Sample Radius to 10 or more, or the read is cut short at the pixel itself:

```
@rgba = sample(0, @P - set(10, 0, 0), "bilinear");
```

Darken the corners. `@res` and `@P` are in pixels:

```
float x = (@P.x - @res.x * 0.5) / @res.y;
float y = (@P.y - @res.y * 0.5) / @res.y;
@Cd *= clamp(1.2 - sqrt(x * x + y * y), 0.0, 1.0);
```

Write layers: a one-channel `luma` layer and a three-channel `tint` layer. Neither is in the Source, so both are created:

```
@luma = dot(@Cd, set(0.2126, 0.7152, 0.0722));
v@tint = @Cd * 0.5;
```

Mix in Input 1 by an amount. Press Create Parameters to add `amount`:

```
@rgba = @rgba * (1.0 - ch("amount")) + @opinput1_rgba * ch("amount");
```

Remap the red channel through a curve. This runs on the CPU, as described above. Press Create Parameters to add `response` as a curve:

```
@Cd *= chramp("response", @Cd.x);
```

Pulse the brightness with time. The node renders anew on every frame:

```
@Cd *= 0.5 + 0.5 * sin(@Time * 3.0);
```

## How closely the GPU matches the CPU

For each value, the GPU's result is held to `|GPU - CPU| <= absolute + relative * max(1, |CPU|)`. The bounds below are what `Tests/Native/NativeImageWrangleGpu_Test.cpp` asserts, on a software GPU. They are not measured figures.

| What is compared | Bound | Where |
|---|---|---|
| A gain, the mask and mix blend, and a read at Sample Radius 0 | relative 1e-6 | `ParityTolerance::arithmetic()` |
| A gain against the Grade node on the CPU | relative 1e-6 | `ParityTolerance::arithmetic()` |
| A box blur loop under Black and Stretch, every filter with reads past the radius, named layers read from two inputs and layers written, a half-scale render | absolute 1e-5 | `ParityTolerance::resampling()` |
| A frame rendered whole against the same frame in strips, on the GPU | identical | `ParityTolerance::exact()` |
| A frame rendered whole against the same frame in strips, GPU against CPU | absolute 1e-5 | `ParityTolerance::resampling()` |
| Snippets that run on the CPU: a `chramp`, a loop that runs too long, a compiler rejection | identical to the CPU | `ParityTolerance::exact()` |
| A snippet fixed after a loop that ran too long, back on the GPU | absolute 1e-5 | `ParityTolerance::resampling()` |
