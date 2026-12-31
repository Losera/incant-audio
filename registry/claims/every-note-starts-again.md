+++
claim = "Every new note starts its envelope again, also when keys overlap or notes sit back to back"
state = "works"
bugs = ["PF-107"]
check = "OfflineRenderTest"
checked = 2026-12-31
+++

Four plucked notes in each of four spacings, at block sizes of 1, 64 and 512. Before this, every
pluck after the first was silent unless there was a gap. Nobody has listened to it yet: on a pad with
overlapping keys, each note now has its own attack.
