+++
claim = "MIDI-fidelity gaps in a real session"
state = "broken"
rank = 14
+++

Triaged 2026-08-16: all pre-existing, none a regression. Monophonic by design (`FaustEngine.cpp:519-524`, deliberate), block-granularity
MIDI (~10.7 ms jitter, documented in-code), a hardcoded 2.0 s tail (`PluginProcessor.h:85`),
no MIDI CC mapping (`PluginProcessor.cpp:288-317`).
