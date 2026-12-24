+++
claim = "The compile gate was assumed to track real plugin success; checked 2026-09-23, and it doesn't"
state = "assumed"
bugs = ["PF-079"]
+++

`faust -lang cpp` accept/reject overstates
render-safety by 11–14pp on the two full archives and the dynamics re-run — see `compile-gate-overstates-success.md` for the number and
the two root-caused failure classes. This is exactly the kind of claim this section
exists to track; it was missing from here even after the defect was filed, which is its
own small instance of the thing `check.sh assumed` is supposed to catch.
What changed on 2026-10-20, and why this claim nonetheless stays: the prompt fix landed
and proved itself on six fresh groq generations of the two exact prompts — 6/6
render-safe, neither original mechanism present. That is evidence about *two prompts*,
not about the gate.
The 11–14pp figure is still the only measured relationship between compile rate and
render-safety, it was measured against a prompt that has since changed twice, and the
post-fix number has never been computed — which is a next item in `../next.toml` and costs $0.
