# First Comp

This page builds a four-node comp: a source image, a Grade, a Merge over a background, and a Write that saves the result to disk. It then renders the comp from the interface and from the command line.

## 1. Start from an image

1. In the node graph, press Tab, type `Read` and press Enter. A file dialog opens.
2. Choose an image, or a file of an image sequence. Natron creates **Read1** reading it. Cancelling the dialog creates no node.
3. With Read1 selected, press 1 to connect it to the viewer.

To read a different file later, double-click Read1 to open its panel and use the folder button next to **Filename**.

If you have no image to hand, use a placeholder source instead: press Tab, type `ColorWheel` and press Enter. The rest of this page works the same with it, and the screenshots use a ColorWheel node so that they need no image file. Wherever the page says Read1, read it as the ColorWheel.

![Step 1: the source in the viewer, with its panel open](../img/getting-started/first-comp-1.png)

The viewer shows the image inside the dotted project frame. The information bar under it gives the image's format and region of definition.

## 2. Grade it with Edit Mode

1. Press Tab, type `Grade` and press Enter to create **Grade1**.
2. Drag Grade1's **Source** input arrow onto the source node.
3. Select Grade1 and press 1 to view it.
4. In Grade1's panel, click the Edit Mode button on the **Gain** row, or hover **Gain** and press **Ctrl+E**. Edit Mode is on: you no longer aim at a small widget, you click and drag anywhere in the window.
5. Press **T** to adjust temperature and tint. The pointer becomes a crosshair with the mode's hint block beside it. Press anywhere in the viewer and drag; Edit Mode takes the press, so you need not aim at the wheel: the temperature and tint disc and the hint block appear where you pressed and stay there while Gain changes as you move.
6. Press **C** to switch to hue and saturation on a trackball, or **S** for hue on x and saturation on y, or **V** for value, and drag again.
7. Press **Enter** or **Esc** to leave Edit Mode, or **Ctrl+E** again. Each stroke is one undo step, so **Ctrl+Z** takes back the last one.

![Step 2: Grade1 after the source, its Gain warmed](../img/getting-started/first-comp-2.png)

The shot below catches step 5 mid-stroke, with the default **Edit Mode Feedback**, **Crosshair + reveal**: the viewer is zoomed out and the press was beside the wheel, so the disc and the hint block sit at the press point clear of the image. Screenshots leave out the pointer, so the crosshair does not show.

![Edit Mode on Grade1's Gain in T, mid-drag from a press beside the wheel, with the disc and hint block at the press point](../img/getting-started/first-comp-edit-mode.png)

The hint block lists the knob's name, its keys, the rate and the gear keys. Hold **Ctrl** for a drag 10 times finer, **Ctrl+Shift** for 100 times finer, or **Shift** for 4 times coarser. How much the hint block explains is set by **Edit Mode Hint Display** (Basic, Advanced or Expert) on the **User Interface** page of the preferences, and how the mode draws its feedback by **Edit Mode Feedback**: **Crosshair + reveal** (the default, as in the shot), **Widget cursor**, which puts the disc on the pointer itself, or **Crosshair only**, which never shows the disc. The [UI Tour](ui-tour.md#edit-mode) covers the rest of Edit Mode.

The node in the graph is labelled `(rgba.rgb)`: Grade processes the red, green and blue channels and leaves alpha alone.

## 3. Merge it over a background

1. Press Tab, type `CheckerBoard` and press Enter to create **CheckerBoard1**, the background.
2. Press Tab, type `Merge` and press Enter to create **Merge1**.
3. Drag Merge1's **B** input onto CheckerBoard1, and its **A** input onto Grade1. B is the background and A the foreground.
4. Select Merge1 and press 1 to view it.

![Step 3: Merge1 puts the graded image (A) over the CheckerBoard (B)](../img/getting-started/first-comp-3.png)

The **Operation** in Merge1's panel is `over`: A is laid over B, which shows through where A's alpha is below 1. The node shows its operation under its name. Once A is connected, Merge1 offers an **A2** input for a further foreground; this comp leaves it empty.

## 4. Write the result

1. Press Tab, type `Write` and press Enter to create **Write1**.
2. Drag Write1's **Source** input onto Merge1.
3. In Write1's panel, set **Filename** to the output path, for example `/tmp/renders/first_comp.####.exr`. The `####` is replaced by the frame number, padded to four digits, and the extension picks the file format.

![Step 4: Write1 after the Merge, with its file name set](../img/getting-started/first-comp-4.png)

**Frame Range** defaults to `Project frame range`, frames 1 to 250 in a new project.

!!! note
    A relative **Filename**, such as `renders/first_comp.####.exr` in the screenshot, is resolved against the folder of the saved project. Create that folder before rendering.

## 5. Save the project

Choose **File > Save Project As** (Ctrl+Shift+S) and save the comp as `first_comp.ntpz`. Natron projects use the `.ntpz` extension.

## Render from the interface

Use one of:

- the **Render** button at the bottom of Write1's panel;
- **Render > Render All Writers** (F5);
- **Render > Render Selected Writers** (F7), with Write1 selected.

The frames are written to the path in **Filename**.

## Render from the command line

`NatronRenderer` renders a saved project without the interface. From the folder holding `first_comp.ntpz`:

```sh
NatronRenderer -w Write1 1-10 first_comp.ntpz
```

`-w Write1` names the Write node to render and `1-10` the frames. Without `-w`, every Write node in the project renders. The command prints a progress line per frame and ends with `Write1 ==> Rendering finished`.

To write somewhere else without editing the project, give an absolute file name after the Write node's name:

```sh
NatronRenderer -w Write1 /tmp/out/first_comp.####.exr 1-10 first_comp.ntpz
```

`NatronRenderer` exits with a non-zero status if the render fails. See [Install](install.md#command-line-help) for the other options and where to find `NatronRenderer` in each artifact.
