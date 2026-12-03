# MaterialX

MaterialX materials render in a renderer once it has a translation backend; Cycles
and MoonRay get theirs in their own milestones, and a renderer without one is not
translated. A renderer with a backend is given its own native nodes: Natron
translates the material's MaterialX network when the renderer asks for it, and the
renderer never sees MaterialX. Storm is not translated. It
draws MaterialX through USD's own MaterialX support, as authored.

## Getting a MaterialX material in

- **Open a `.mtlx` file in USDRead.** The file becomes a scene with its materials
  under `/MaterialX`; see [USDRead](USDRead.md).
- **Reference it from a USD layer.** A `.usda` that references the `.mtlx` file
  composes the same materials, wherever the reference puts them.

Bind the material to geometry as for any other material (USDAssignMaterial).
Nothing about the translation is set on a node: a material that carries a
MaterialX network is translated for Cycles or MoonRay on its own.

## What is translated

The standard MaterialX nodes are mapped to the renderer's own. A node that
MaterialX implements as a nodegraph is expanded into its parts first, so a
nodedef from a library needs no mapping of its own as long as everything inside
it is mapped. Primvar names set on `geompropvalue` and `texcoord` nodes, and
input defaults, are kept. Nested nodegraphs are flattened; graph inputs become
the values they were set to.

A material is translated whole or not at all. Where a renderer takes a surface,
displacement or volume terminal, the matching MaterialX terminal feeds it; a
terminal the renderer cannot take makes the material untranslatable.

Translation is per material and on demand, so a scene costs in proportion to the
materials the renderer asks for. Editing one material re-translates that
material only. A translation is kept for its prim until that prim is dirtied,
added again or removed, so a scene that is re-added translates its materials again.

## Native networks win

A material that already has a network for the renderer, `outputs:cycles:surface`
for Cycles or `outputs:moonray:surface` for MoonRay, keeps it in that renderer:
the MaterialX network is ignored there. The same material still uses its
MaterialX network in a renderer that has no network of its own on it. A
material with no MaterialX network is never touched.

## Colour

- A colour constant that carries a colour space is converted into the project's
  OCIO working space. A constant with no colour space is taken to be in the
  working space already.
- A texture's colour space is not converted: it is passed to the renderer as its
  OCIO colour space name, and MaterialX names such as `srgb_texture` map to the
  project config's names.
- A colour space the project's OCIO config cannot resolve is an error naming
  it. The material falls back to magenta, as below. A project with no usable OCIO
  config resolves nothing, so every material that carries a colour space falls
  back the same way, with "no OCIO config" as the error.

## Magenta fallback

A material that cannot be translated renders flat, unlit magenta (1, 0, 1) in
place of a half-translated look. A material falls back when:

- it uses a node with no MaterialX nodedef, or with no mapping for the renderer;
- it uses a custom nodedef that has neither a nodegraph implementation nor a
  mapping;
- it has a colour space the OCIO config does not know.

The render shows a warning, one line per missing node:

```
<Renderer> cannot translate MaterialX node <nodedef> (<detail>) in materials: <material>, <material>
```

The detail is left out when there is none. A problem that belongs to no
single node, such as an unknown colour space, reads:

```
<Renderer> cannot translate the MaterialX networks (<detail>) of materials: <material>
```

Materials are listed by prim path. Fix the material and the line is gone at the
next sync.

## Approximations

Where a renderer only approximates a MaterialX input, the material still
renders as translated. If the input is set away from its MaterialX default, an
info note says so, once per input and not once per material:

```
<Renderer> only approximates input <input> of MaterialX node <nodedef> in materials: <material>
```

An approximated input left at its default produces no note. Notes are info,
never a warning, and do not make a material fall back.

## Custom libraries

The standard MaterialX libraries are loaded together with every library found
under the directories on USD's `PXR_MTLX_PLUGIN_SEARCH_PATHS`, once per process. Set the variable before
starting Natron. A custom nodedef implemented as a nodegraph in such a library
translates like a built-in node; one with no implementation and no mapping falls
back to magenta.

## Coverage

Which nodes each renderer translates is listed per renderer, as backends are
added.

### Cycles

Coverage is listed here as the Cycles backend is added.

### MoonRay

Coverage is listed here as the MoonRay backend is added.
