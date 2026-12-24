+++
claim = "The retry loop never saw the program it was repairing"
state = "broken"
rank = 2
bugs = ["PF-081"]
+++

**The product path was fixed 2026-12-23 (#131):** a retry now carries the failed program when
it fits the provider's limit. On groq that is 46 of 207 recorded retries. It stays open because nobody has measured whether that rescues
more patches. What follows describes the behaviour before the fix.
The corrective message is the original natural-language prompt plus the diagnostic; the
failing code is used only to *compute* the diagnostic and is never placed in the message,
and there is no conversation history — so every attempt regenerates from the unchanged spec
instead of editing a visible program (`bench/repair_ab_core.py:107`). The shipping product
mirrors it exactly: `prior_source` is read only from an Iterate/refine request
(`llm/generate.py:570`), while a Fresh-mode compile-error retry sends `prompt + error_context`
(`:297-302`) with the same blindness. The corroborating signal was already on record without
the cause named — `llm/generate.py:183-186`, "a simple reverb" failing the **identical**
delay-range error three attempts running despite the fix already being in the system prompt.
This is what falsified PF-076's caret-anchoring mechanism; the A/B *result* stands, and the
pre-registered WP3 experiment behind it found source-line visibility dominant at
**p ≈ 5.3e-10** against p = 0.545 for diagnostic content, over 960 records. The fix names
its own reusable part: `preflight_prior_source` (`llm/generate.py:578`) is the existing
token-budget guard. ADR-043 scopes this as step 1, before any routing change.
