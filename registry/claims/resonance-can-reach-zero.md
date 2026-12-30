+++
claim = "A generated patch that breaks at one end of a knob is repaired once, then plays with a warning"
state = "works"
check = "python3 -m pytest tests/test_knob_ends.py"
bugs = ["PF-085"]
+++

`llm/knob_ends.py` plays every generated patch for two seconds with each control at its
lowest and its highest, as well as where it starts, and for up to ten while it keeps getting
louder. If the output isn't a number, or goes 24 dB past full scale, or the patch crashes, the
model gets one repair out of its three attempts. The repair replaces the patch only if it is
certainly better. Otherwise the first patch plays, and the status line says which knob breaks
it. A patch that still crashes isn't loaded.

On the 212 different patches in the two saved efficacy archives (Faust 2.70.3), it finds all
seven that are fine at the start and break at one end. It finds nothing in 191, 11 already
break where they start, two make no sound at any setting, and one has too many channels to
check. It takes about half a second. A silent patch counts as unchecked: it never replaces
another one, and the user isn't warned about it.
On Faust 2.95.5 three of the seven are fine, because its filter library was repaired.

It says nothing about two knobs moved together, a knob halfway, code typed by hand, or how a
patch sounds. A second version (A/B) gets the same check and warning. How often the repair works has not been measured: that needs a model.
