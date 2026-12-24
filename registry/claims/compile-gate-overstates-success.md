+++
claim = "The compile gate systematically overstates success"
state = "broken"
rank = 1
bugs = ["PF-079"]
+++

Of the patches the oracle can judge, groq compiles 91% and renders **80%** safely (n=100);
ollama compiles 87% and renders **73%** safely (n=112). *(Corrected 2026-12-24: this said
"25–40pp below compile rate", which counted patches the oracle cannot judge as unsafe. The
26 broken patches are real; the gap is 11–14pp.)*
26 compiled-but-broken patches: silence, NaN/Inf, up to **+715 dB** runaway gain, DC offset
up to 39.5 (`docs/records/efficacy-adversarial-review-2026-09-23.md` §B1). Two
`dynamics`-category idioms fail *identically* across two independent generator models and
are root-caused directly against the Faust stdlib, not inferred: an **upward expander's
makeup gain has no floor** before `ba.linear2db` (`basics.lib:163`; `ma.MIN` at single
precision puts the floor at −758.6 dB, so the gain follows the signal to +728.6 dB at the
silence limit), and a **brick-wall limiter's `select2` arms are inverted**
(`basics.lib:1888` — `select2(c,a,b)` returns `a` when `c` is *false*, so every sample at
or below threshold is replaced by the threshold constant). Both compile and type-check
silently, which is the entire point.
**The prompt fix landed 2026-10-20** (`ff7ec5b`): a STRICT RULES clause clamping
`gain_db` and steering threshold logic to `ba.if`, funded by a measured stdlib trim, with
a same-day quota-spending benchmark — **6/6 render-safe on fresh groq generations for the
two exact prompts, zero occurrences of either original mechanism**
(`docs/records/pf079-prompt-fix-landed-2026-10-20.md`). Two oracle red cases
(`runaway_expander`, `inverted_limiter`) landed 2026-10-18.
**Three things keep this open.** No post-fix base rate exists across the wider `dynamics`
category; none of the six samples reached for `select2` at all, so the arm-order half of
the rule is unexercised; and a third instance — `dynamics-01`/L3, "a compressor with
threshold, ratio, attack, and release", calling the real `co.compressor_stereo` rather
than a hand-rolled formula — compiles, renders **completely silent**, and is not traced
(`bench/results/oracle_20261014_session_kit.json`). Until that number exists, every
reliability claim this project makes is downstream of an unmeasured quantity.
