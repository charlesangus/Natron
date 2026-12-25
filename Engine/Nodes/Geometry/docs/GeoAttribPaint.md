# GeoAttribPaint

Tolerance: none recorded.

GeoAttribPaint paints point attributes, such as a colour `Cd` or a float `mask`, with a brush in the Viewer's 3D view. Its output is the geometry on its Source input with every attribute listed in the Attributes table painted in. Only point attributes are painted: vertex and primitive attributes are left alone.

## Painting in the 3D view

1. List the attributes to paint in the **Attributes** table on the Attributes page. A listed attribute the input lacks is created: colours at (1, 1, 1), floats and integers at 0.
2. Choose the attribute to paint in **Attribute** on the Main page.
3. Open the GeoAttribPaint panel and view the node in the 3D view. While its panel is the paint target, a brush cursor follows the pointer and the attribute is shown on the geometry.
4. Drag over the geometry. Each drag is one stroke and one undo step: Ctrl+Z removes the last stroke. Undo is ignored while the pen is down.

The mouse button and modifier choose what a drag does. Each combination has its own knob on the Brush page:

| Drag | Knob | Default |
| --- | --- | --- |
| Left button | Left Button Operation | Paint FG |
| Shift + left button | Shift Left Button Operation | Smooth |
| Ctrl + left button | Ctrl Left Button Operation | Erase |
| Middle button | Middle Button Operation | Paint BG |
| Shift + middle button | Shift Middle Button Operation | Smooth |
| Ctrl + middle button | Ctrl Middle Button Operation | Erase |

Each of them offers:

- **Paint FG** paints the foreground value (Foreground Color, Foreground Float or Foreground Integer, by the attribute's type) with Paint Mode.
- **Paint BG** paints the background value (Background Color, Background Float or Background Integer) with Paint Mode.
- **Smooth** blends each point toward the mean of its neighbours.
- **Erase** fades the paint back to the input's value.
- **Sample FG** and **Sample BG** set the foreground or background value to the attribute's value at the clicked spot.

Navigation wins over painting: where the viewer's navigation preset binds the middle button or Ctrl + left button to navigation, that operation cannot be reached there.

**Resizing the brush:** hold Ctrl+Shift and drag left or right with the left button, or turn the mouse wheel. This scales **Spray Size** when Shape is Screen and **Radius** otherwise, and each resize is one undo step.

**Pen pressure:** with a tablet, **Opacity Pressure** and **Radius Pressure** set how far pressure scales the opacity and radius of each sample.

## What the brush reaches

**Shape** picks the points a sample affects:

- **Volume**: points within Radius of the hit, through the surface.
- **Surface**: points within Radius of the hit, reached over the surface from it, so the brush does not bleed through thin geometry.
- **Screen**: points that land within Spray Size pixels of the cursor.
- **Fill**: every point.
- **Nearest Point**: the point nearest the hit.

Inside the brush, **Opacity** is the strength at the centre and **Soft Edge** is the outer part of the radius, as a fraction of it, over which the brush fades to zero.

When no polygon is under the cursor (point clouds, curves, packed primitives), the hit is the point nearest the view ray within Spray Size pixels. Surface then acts as Volume. Packed primitives are never hit as surfaces, but their anchor points paint like any point.

Restrictions narrow the points further:

- **Group** limits new strokes to a point group pattern: point numbers (`0-10`), group names, `*` or `@attr op value` comparisons. Empty paints every point. Each stroke keeps the pattern it was painted with, so changing Group does not change earlier strokes. Patterns of point numbers tie the strokes to the input's numbering when they are replayed.
- **Connected Only** paints only the connected piece the brush hits.
- **Front Face Only** paints only points that face the camera as the hit does. It has no effect with the Surface shape.
- **Visible Only** paints only points the camera sees. **Visibility Bias** is how far, in world units, an occluder must lie in front of a point to hide it. Raise it if visible points are skipped, lower it if hidden points are painted.

## Paint Mode

**Paint Mode** sets how a painted value combines with the attribute, component by component for colours: **Over** replaces it, **Add** adds to it, **Maximum** and **Minimum** keep the larger or smaller, **Multiply** multiplies.

Integer attributes are not blended, because they usually name regions. Paint FG, Paint BG and Erase apply to an integer point only where the stroke's weight is at least 0.5, and Smooth leaves integers unchanged.

## Symmetry

With **Enable Mirroring** on, each new stroke is painted a second time, reflected through the plane through **Origin** with normal **Direction**. Where the two passes overlap, Add and Multiply apply twice. The setting is stored with each stroke, so changing it affects only new strokes.

## Stored strokes and the point cache

Every stroke is recorded with its brush settings and, for each sample, the camera, the screen position, the hit position and normal, the hit primitive and the place on it, and the `uv` at the hit. The recorded strokes are kept in the project.

The node also keeps a point cache: for each attribute, the painted value and how strongly it is painted at every point. The output sets each listed attribute to the input's value blended toward the painted value by that strength. A new stroke is added to the cache, so only that stroke is computed.

The cache belongs to the input's point count. When the count changes, or the cache was not saved, the node replays every stroke onto the current input with **Recache Method** and builds a new cache. A sample the method cannot place is skipped, and the node warns with the number skipped.

**Recache Method** sets how a replayed sample finds its place on the current input:

- **Original Values** keeps each sample's recorded hit. It suits Volume brushes and point clouds that rays cannot hit.
- **Re-Send Rays** casts each sample's view ray again at the current geometry. It suits geometry that was retopologized but keeps its shape.
- **Primitive UV** places each sample at the same spot of the same primitive, so with unchanged topology the paint follows animated geometry. A sample whose primitive is gone is skipped.
- **Texture UV** places each sample where its recorded `uv` lies on the current geometry. It suits geometry that was retopologized and moved but keeps its UV layout. A sample whose `uv` matches no triangle is skipped.

The Recache page controls the cache:

- **Recache Strokes** replays every stroke with Recache Method and replaces the cache, even when the point count is unchanged. Use it to move the paint onto changed geometry.
- **Save Point Cache To Project** stores the cache in the project, so a reopened project needs no replay. Off, the project is smaller and the strokes are replayed when it is opened.
- **Bypass Point Cache** replays every stroke at every cook, so the paint follows an animated input or a changing point count. It is slower on large geometry.
- **Update Point Cache On Stroke** adds each new stroke to the cache and turns Bypass Point Cache off. Off, the cache keeps the strokes it has, and Bypass Point Cache should be on to see the newer strokes; the node warns until it is.
- **Clear Stroke History** removes the recorded strokes and keeps their result in the cache, which keeps the project small after a long session. After it, Bypass Point Cache and Recache Strokes have no strokes to replay: the node warns and outputs the cache as it is.

On the Main page, **Reset All Changes** removes every stroke and the cache, so the input passes through with the listed attributes at their defaults. On the Attributes page, **Reset Attribute** removes the strokes and cached paint of the attribute chosen in Attribute only.

## The Attributes table

Each row of **Attributes** has an **Attribute Type** and an **Attribute Name**. Double-click a type cell to pick the type from a menu: **Color** (three floats), **Float** or **Integer**. Double-click a name cell to type the name. In a script the table stores the types as `color`, `float` and `integer`.

- Paint belongs to an attribute's name, not to a row. **Add...** appends a Color row named `attrib` (or `attrib1`, `attrib2` and so on when that name is listed), which starts unpainted; the attribute being painted stays the one chosen in **Attribute** until another is chosen there. Adding, removing or reordering rows never moves paint between attributes.
- Renaming a row that has paint moves its strokes and cache to the new name, and Attribute follows the rename. A name another row also holds, or still holds after the edit, is not a rename, so its paint stays.
- The type of a row cannot change while it has paint: the cell reverts and the node warns. Use Reset Attribute first.
- Deleting a row keeps its strokes, which apply again if a row of that name and type returns.
- If the input already has a point attribute of that name with another type or size (for example a one-float `Cd`), the node stops with an error naming both. A vertex or primitive attribute of the same name is left alone, and the node warns that it hides the painted point attribute downstream.

## Files

The strokes and the cache can live in `.ngeo` files instead of the project:

- **Move Strokes To File** writes the strokes to **Strokes File** and removes them from the project. **Load Strokes From File** reads them back into the project and clears the path.
- **Move Baked Geometry To File** writes the cache to **Baked Geometry File** and removes it from the project. **Load Baked Geometry From File** reads it back into the project and clears the path.

With an empty path, a Move button writes next to the saved project and fills in the path. A file is read whenever the project holds no strokes or cache of its own. Painting a new stroke while the strokes are in a file stores all of them in the project again.

## Paint On Displayed Node

Normally the brush hits the node's input. With **Paint On Displayed Node** on, it hits the geometry the viewer shows instead, so a version deformed further down the graph can be painted. The paint still lands on the input's points by number, so the shown geometry must have the same point count as the input. If it does not, nothing is painted and the viewer says why.

## How the attribute is shown

While the panel is the paint target, the 3D view shows the chosen attribute in place of the geometry's own colours: floats as grey from 0 to 1, colours as themselves, and integers as a distinct colour per value. With **Display Group** on, points that Group leaves out are shown red. **Show Brush Path** draws the samples of the stroke being painted. With the panel closed, the view shows the output as it is.
