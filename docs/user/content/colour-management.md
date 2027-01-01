# Colour management: the picture and the monitor

Two separate things decide what you see in a viewer.

- **The picture.** The project's working colour space, the viewer's Display, View and Look, and
  any Viewer Process say what the picture should look like on a given kind of display, for
  example an sRGB display. This is part of the work: renders and exports use the same choices.
- **The monitor.** No real monitor matches its nominal display exactly. A monitor profile is an
  ICC file that describes how this particular screen reproduces colour. Natron uses it to correct
  only what the viewers draw on that screen, as the last colour step before Gamma. Renders,
  exports, colour pickers and pixel values never change with the monitor profile.
  Node previews, thumbnails and the rest of the interface are not corrected.

With no monitor profile, Natron assumes the screen matches the viewer's Display.

## Choosing where the profile comes from

The setting is in Preferences, on the Color Management page.

| Monitor Profile | What it does |
| --- | --- |
| Automatic | Uses the profile the desktop gives each screen, through colord or the screen's `_ICC_PROFILE` property. A screen without one is shown uncorrected. Moving a viewer to another screen switches to that screen's profile. |
| Choose File | Uses the ICC file in **Monitor Profile File** on every screen. A changed file is read again on a reload or the next launch. |
| None | Corrects no screen. The viewers assume the screen matches their Display. |

Automatic picks up a new profile while Natron runs: when the desktop installs or changes a
screen's profile, the viewers redraw with it without a restart.

The profile must be an RGB display profile. A printer profile, a CMYK profile or a damaged file is
ignored, and the viewer's tooltip says why.

## Checking whether your screen has a profile

On an X11 desktop, run this in a terminal:

```sh
xprop -root _ICC_PROFILE | head -c 200
```

A line starting with `_ICC_PROFILE(CARDINAL) =` followed by numbers means the screen has a
profile. `no such atom` or `not found` means it has none. Automatic also asks colord, so a profile
that colord holds counts even if this property is empty.

## A monitor calibrated in its own hardware

Some monitors are calibrated inside the monitor itself, to a standard such as sRGB, Rec.709 or
Display P3, and need no correction from the computer. For such a monitor:

1. Set **Monitor Profile** to **None**.
2. In each viewer, choose the Display that matches the standard the monitor is calibrated to.

A desktop profile for such a monitor would correct it a second time.

## The viewer's monitor status

The info row under each viewer shows a short monitor status. Its tooltip says where the profile
came from, and the Display menu's tooltip repeats the status.

| Status | Meaning |
| --- | --- |
| Monitor: *profile name* | The profile is applied to this screen. |
| Monitor: preparing | A profile made of colour tables is being prepared. The screen is shown uncorrected until it is ready; the interface stays responsive meanwhile. |
| Monitor: none | No profile was found for this screen. |
| Monitor: off | Monitor Profile is set to None. |
| Monitor: desktop | A Wayland session: see below. |
| Monitor: searching | Natron is still asking colord. |
| Monitor: not applied | A profile exists but this viewer cannot use it. The tooltip says why. |

A profile is not applied when the viewer's View is for data rather than a picture, when the View
is for an HDR display, or when the colour configuration does not relate the Display to CIE XYZ.
In these cases the viewer shows the picture as it would without a profile, and the tooltip says
that the screen is assumed to match the Display.

## Viewer Process output

When a Viewer Process has **Process Output** set to **Display Encoded**, its output is taken to be
encoded for the viewer's Display and View already. The viewer still applies the monitor profile
to it, as if it had gone through that Display and View. The cases above in which a profile is not
applied hold here too.

## Wayland

In a Wayland session the desktop corrects the monitor itself, so Automatic applies nothing and the
status reads **Monitor: desktop**. Choose File still applies the file you choose, so avoid it in a
Wayland session that already corrects the screen, or the picture is corrected twice.

## The 3D viewport

The 3D viewport uses the same Display, View and monitor profile as the 2D viewer of the same
viewer, so a scene and an image look alike on the same screen.
