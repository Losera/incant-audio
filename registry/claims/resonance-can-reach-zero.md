+++
claim = "A generated patch that breaks at one end of a knob is repaired once, then plays with a warning"
state = "works"
check = "python3 -m pytest tests/test_knob_ends.py"
bugs = ["PF-085"]
+++

`llm/knob_ends.py` plays every generated patch for two seconds with each control at its
lowest and its highest, as well as where it starts. If the output isn't a number, or runs
24 dB past full scale, or the patch crashes, the model gets one repair out of its three
attempts. If that doesn't help, the user gets the better of the two and the status line says
which knob breaks it.

On the 212 different patches in the two saved efficacy archives (Faust 2.70.3), it finds all
seven that are fine at the start and break at one end. It finds nothing in 193, 11 already
break where they start, and one has too many channels to check. It takes about half a second.

It says nothing about two knobs moved together, a knob halfway, code typed by hand, or how a
patch sounds. How often the repair works has not been measured: that needs a model.
