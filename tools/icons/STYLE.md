# Node icon style

Node icons are SVG line drawings in one colour, with an accent colour only where
colour is what the node is about. The Geo and Pyro icons are the reference for the
line style. Every rule below can be checked by looking at the file or at the icon
drawn at 20 px.

## Canvas and lines

- `viewBox="0 0 24 24"`, `width="24" height="24"`.
- Lines are `stroke="currentColor"` with `stroke-width="2"`,
  `stroke-linecap="round"` and `stroke-linejoin="round"`, set on the root `<svg>`
  with `fill="none"`. `ThemedIcon` replaces `currentColor` with the line colour
  and thins the 2-unit stroke to the theme's weight, so write exactly these
  values. A solid shape uses `fill="currentColor" stroke="none"`.
- On a node the line colour is white or black, whichever contrasts better with
  what the icon is drawn over: the plugin-icon frame (in the node graph and the
  dope sheet), the node's own colour when the icon sits on the body, or the theme
  base colour when it sits beside the body. The rule is the one node labels use: black above
  a WCAG relative luminance of 0.179, white at or below it
  (`ThemedIcon::contrastingLineColor()`). Elsewhere, in panels and menus, lines take
  the theme's text colour. Draw one icon; never draw a separate light or dark copy.
- No other stroke widths, no dashes, no opacity, no gradients, no filters, no text.
- Centre the content on the `viewBox` and let it span about 20 units on its long
  side, leaving a 2-unit margin. `tools/icons/recentre_icons.py --check Gui/Resources/Images/NativeNodes`
  lists icons more than one unit off-centre.

## Legibility at 20 px

The node graph draws icons at 20 px. At that size one viewBox unit is under a
pixel, so:

- Keep gaps between parallel lines at least 2 units wide.
- Use no detail smaller than 3 units; drop it rather than shrink it.
- Use at most about six separate strokes or shapes; the icon is a sign, not a
  picture of the effect.
- Look at it drawn at 20 px, on a node, before committing.

## Accents

An accent is a fill or stroke in one of the palette colours, listed once in
`ThemedIcon::accentPalette()` (`Gui/ThemedIcon.cpp`):

| Name  | Hex       |
|-------|-----------|
| red   | `#ff2a3d` |
| green | `#14a02a` |
| blue  | `#2b86ff` |

- Write an accent exactly as listed: lowercase `#rrggbb`, as an attribute
  (`fill="#14a02a"`) or a style declaration (`style="fill:#14a02a"`). No other
  colour, spelling, `rgb()` or named colour may appear;
  `ThemedIcon.ShippedNodeIconsUseOnlyThePalette` fails on any.
- Use at most two accents in one icon. The Bayer tile of the raw nodes is the one
  exception: its red, green and blue squares count as a single accent.
- Use an accent only where colour is the meaning:
  - keyers: green, on the thing being keyed out;
  - hue and saturation tools: the colour being changed;
  - channel tools: red, green and blue for the channels they move;
  - raw nodes: the Bayer tile.
  Any other node stays a plain line drawing.
- The icon must still read if every accent is drawn in the line colour. An accent
  marks a part of the drawing; it never carries the shape alone, because no single
  colour keeps contrast against every node colour a user can pick.
- Accents are drawn as they are in every enabled state, whichever line colour the
  background picks. A checked (On) icon takes the selection colour for its lines
  only. A disabled icon dims its lines and accents 40% towards the colour it is
  drawn over: the node or frame colour on a node, the theme base colour elsewhere.
  So do not draw a separate disabled variant.

The palette was chosen to keep at least 2.4:1 contrast against both the dark
plugin-icon frame and a light theme base, and a visible hue difference from every
default node category colour. Change it only in `ThemedIcon`, and redraw any icon
that used a removed colour.

## Shared glyphs

Icons in one family share a glyph, so the family reads at a glance:

| Family | Glyph |
|--------|-------|
| Blurs | a drop |
| Time nodes | a dial: short arcs running along a circle, not radial ticks |
| I-nodes (a filter driven per pixel by an input) | the family glyph above a ramp strip |
| Colour-pick keyers | a dropper |
| Screen keyers | a figure inside a green screen frame |

Reuse the existing path data for a shared glyph rather than redrawing it, so the
glyph is identical across the family.
