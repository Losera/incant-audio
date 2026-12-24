+++
claim = "A saved project reopens with its patch and knob values"
state = "works"
check = "tools/check.sh full"
+++

**State persistence** (save patch + knob values, reopen, recompile). Implemented `c34bbb6`;
covered by `EditorSessionTest`.
