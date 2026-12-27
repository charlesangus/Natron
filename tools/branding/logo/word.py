"""The "nucleon" wordmark: a monoline geometric lowercase after Herbert
Bayer's 1925 Universal alphabet, drawn as one clean outline per letter.

Glyphs sit in a 100-unit box, baseline at y=100, x-height 70. Contours are
lists of ("M", x, y), ("L", x, y), ("A", r, large, sweep, x, y) and ("Z",).
"""
import math

X, W = 70.0, 19.0
TOP = 100.0 - X
OV = 2.5                      # round strokes overshoot the x-height and baseline
RO = X / 2 + OV               # one outer radius for every curve: n, u, c, e and o
RI = RO - W
CY = TOP + X / 2
BAR = 15.5                    # the e's crossbar, a little lighter than the stroke
TERMINAL = 40.0               # c and e end on radial cuts this far off horizontal
ADV = 2 * RO
# Space between letters by the shapes that face each other: straight stems
# need the most, two bowls the least, the open side of the c less again.
GAP = {"ss": 12.0, "sr": 11.0, "rs": 11.0, "rr": 9.0, "os": 11.0}
SIDES = {"n": "ss", "u": "ss", "c": "ro", "l": "ss", "e": "rr", "o": "rr"}


def _on(r, deg):
    a = math.radians(deg)
    return RO + r * math.cos(a), CY + r * math.sin(a)


def _n():
    """A plain arch, as in the Universal alphabet: no stem above the curve."""
    return ADV, [[("M", 0, 100), ("L", 0, CY), ("A", RO, 0, 1, ADV, CY), ("L", ADV, 100),
                  ("L", ADV - W, 100), ("L", ADV - W, CY), ("A", RI, 0, 0, W, CY),
                  ("L", W, 100), ("Z",)]]


def _u():
    """A plain bowl between two stems, as in the Universal alphabet."""
    return ADV, [[("M", 0, TOP), ("L", W, TOP), ("L", W, CY), ("A", RI, 0, 0, ADV - W, CY),
                  ("L", ADV - W, TOP), ("L", ADV, TOP), ("L", ADV, CY), ("A", RO, 0, 1, 0, CY),
                  ("Z",)]]


def _c():
    a = TERMINAL - 2.0
    return _on(RO, a)[0], [[("M", *_on(RO, a)), ("A", RO, 1, 1, *_on(RO, -a)),
                            ("L", *_on(RI, -a)), ("A", RI, 1, 0, *_on(RI, a)), ("Z",)]]


def _l():
    return W, [[("M", 0, 0), ("L", W, 0), ("L", W, 100), ("L", 0, 100), ("Z",)]]


def _o():
    return ADV, [[("M", 0, CY), ("A", RO, 1, 1, ADV, CY), ("A", RO, 1, 1, 0, CY), ("Z",)],
                 [("M", W, CY), ("A", RI, 1, 0, ADV - W, CY), ("A", RI, 1, 0, W, CY), ("Z",)]]


def _e():
    """A ring with the bar through its middle. The bar's lower edge runs
    straight out to the outer curve, so the top of the letter ends flush with
    it; the lower stroke ends on a radial cut like the c."""
    h = BAR / 2
    xo, xi = math.sqrt(RO * RO - h * h), math.sqrt(RI * RI - h * h)
    body = [("M", RO + xo, CY + h), ("L", RO - xi, CY + h), ("A", RI, 0, 0, *_on(RI, TERMINAL)),
            ("L", *_on(RO, TERMINAL)), ("A", RO, 1, 1, RO + xo, CY + h), ("Z",)]
    eye = [("M", RO + xi, CY - h), ("A", RI, 0, 0, RO - xi, CY - h), ("Z",)]
    return ADV, [body, eye]


GLYPHS = {"n": _n, "u": _u, "c": _c, "l": _l, "e": _e, "o": _o}


def _f(v):
    return f"{v:.2f}".rstrip("0").rstrip(".")


def word_path(x, baseline, scale, text="nucleon"):
    """Path data (fill-rule evenodd) and advance width of the word."""
    out, pen, prev = [], 0.0, None
    for ch in text:
        adv, contours = GLYPHS[ch]()
        if prev:
            pen += GAP[SIDES[prev][1] + SIDES[ch][0]]
        ox, oy = x + pen * scale, baseline - 100.0 * scale
        for contour in contours:
            for cmd in contour:
                if cmd[0] in "ML":
                    out.append(f"{cmd[0]}{_f(ox + cmd[1] * scale)},{_f(oy + cmd[2] * scale)}")
                elif cmd[0] == "A":
                    r = _f(cmd[1] * scale)
                    out.append(f"A{r},{r} 0 {cmd[2]} {cmd[3]} "
                               f"{_f(ox + cmd[4] * scale)},{_f(oy + cmd[5] * scale)}")
                else:
                    out.append("Z")
        pen += adv
        prev = ch
    return " ".join(out), pen * scale
