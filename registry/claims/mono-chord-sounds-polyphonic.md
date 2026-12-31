+++
claim = "The instrument plays one note at a time: in a held chord only the last note stays"
state = "works"
bugs = ["PF-075"]
check = "OfflineRenderTest"
checked = 2026-12-31
+++

Five notes, 64 ms apart, all held. The earlier four stop at once. A reverb in the patch keeps them
ringing for a moment, and then only the last one is left. This is by design (`FaustEngine::noteOn`),
but someone who plays chords will miss the others.
