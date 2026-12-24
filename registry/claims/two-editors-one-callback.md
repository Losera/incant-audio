+++
claim = "Two simultaneously-open editors race on one callback slot"
state = "broken"
rank = 13
bugs = ["PF-084"]
+++

A REAPER FX-chain editor plus a floating window, or two hosts
embedding the same instance, both overwrite the processor's single-slot compile
callbacks — only the last-constructed editor's grid/face updates on a later compile.
