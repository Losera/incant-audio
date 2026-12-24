+++
claim = "The full 125-cell efficacy grid runs end to end on a local model"
state = "works"
checked = 2026-08-28
+++

**The full 125-cell efficacy grid runs end to end** 2026-08-28, `ollama qwen2.5-coder:7b`
(CPU), PF-041/PF-042-fixed judge — `bench/results/efficacy/efficacy_ollama_20260828_judged.json`.
Compile rate 84–92% retry-corrected and tier-independent; semantic fidelity declines
monotonically, judge mean 1.57/2 (L4) → 0.36/2 (L0). The pipeline degrades gracefully.
