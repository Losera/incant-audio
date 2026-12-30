+++
claim = "A patch that finishes compiling while the editor window is closed is there when it opens"
state = "works"
check = "tools/check.sh loops"
bugs = ["PF-083"]
+++

`EditorSessionTest` scenario 77 closes the window before a compile ends. The patch still goes
live, and a new window shows its knobs and no error. If that compile fails, the patch before
it is still there.
