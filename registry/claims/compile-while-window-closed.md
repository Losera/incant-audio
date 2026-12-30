+++
claim = "A generation goes on when the window closes, and the patch is there when it opens"
state = "works"
check = "tools/check.sh loops"
bugs = ["PF-083"]
+++

`EditorSessionTest` scenario 78 closes the window during a generation. The patch goes live,
and a new window shows its knobs and prompt, then asks for its face and second version. A
window that opens during it says so. If it fails, or if it was a plan, the next window shows
that. Scenario 77 does the same for a compile. Every generator in these tests is a fake.
