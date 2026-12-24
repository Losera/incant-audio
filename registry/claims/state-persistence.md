+++
claim = "A saved project reopens with its patch and knob values"
state = "works"
check = "cmake --build host/build --target StatePersistenceTest && $(find host/build -type f -name StatePersistenceTest)"
+++

**State persistence** (save patch + knob values, reopen, recompile). Implemented `c34bbb6`;
covered by `StatePersistenceTest` and `EditorSessionTest`.
