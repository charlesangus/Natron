# DeepColorLookup

Tolerance: none recorded.

## Behaviour

Remaps every deep sample's colour through the LUT curves: each selected channel goes through the master curve and then through its own red, green or blue curve. Every curve is the identity by default, a cubic through (0, 0) and (1, 1), extended past its end points along its slope there.

Source and Target are colours to pick in the viewer with the eyedropper; they are not saved with the project. Set RGB adds a point to each of the red, green and blue curves at Source's channel, with Target's channel as its value. Only their red, green and blue are used.

Channels picks the channels rewritten; A, Z and ZBack are never changed. With Unpremult on, each value is divided by its sample's alpha first and multiplied by it again after, and a sample whose alpha is zero is left unchanged. The result is blended with the original by Mix times the Mask input times the Deep Mask channel; Mix at 0 passes the input through untouched.
