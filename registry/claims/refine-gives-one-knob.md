+++
claim = "Refine produced a degenerate 1-knob patch"
state = "broken"
rank = 6
bugs = ["PF-072"]
+++

Needs a captured repro. `groq`/`gpt-oss-120b`, "reverb with chorus" as a refine over a
working reverb → a single dry/wet knob where New mode gave a full patch. Refine *mechanism*
verified correct on `gemini` afterward — this is model variance, not routing, but a bad
experience regardless.
