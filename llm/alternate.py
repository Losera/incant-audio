"""A second patch for the same prompt, from a different model (ADR-049 step 3).

The host asks for this after the first patch is already playing, so the first one never
waits. Both patches go through the render oracle and the response says what it found. The
oracle can tell a broken patch from a working one. It cannot tell which sounds better, so
two safe patches are returned with no preference and the user chooses by ear.
"""
from __future__ import annotations

import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import Any, Callable

import providers

# The first patch is already playing, so this can take longer than a normal generation.
BUDGET_S = 240.0
PER_ATTEMPT_S = 110.0
RENDER_TIMEOUT_S = 60

_BENCH = Path(__file__).resolve().parent.parent / "bench"


class NoSecondModel(ValueError):
    """There is no second model this prompt may be sent to."""


def second_provider(first: str) -> str:
    """Which provider writes the second patch.

    Privacy rule (ADR-049 decision 2): a local model is always allowed, and a cloud
    vendor only when the user names one in PLUGINFORGE_SECOND_PROVIDER.
    """
    chosen = os.environ.get("PLUGINFORGE_SECOND_PROVIDER", "").strip()
    if chosen.lower() in {"off", "none", "0"}:
        raise NoSecondModel("PLUGINFORGE_SECOND_PROVIDER turns the second model off")
    if not chosen:
        chosen = next((name for name, spec in providers.PROVIDERS.items()
                       if spec.prompt_use == "local" and name != first), "")
        if not chosen:
            raise NoSecondModel(
                f"{first} is the only local model. Set PLUGINFORGE_SECOND_PROVIDER to "
                "also send prompts to a cloud vendor")
    providers.get_spec(chosen)
    if chosen == first:
        raise NoSecondModel(f"{first} already wrote the first patch")
    providers.assert_free(chosen)
    problem = providers.check_credentials(chosen)
    if problem:
        raise NoSecondModel(problem)
    return chosen


def check_render(faust_code: str) -> dict[str, Any]:
    """{"status": "safe" | "unsafe" | "unchecked", "why": [...]}.

    Unchecked is never treated as a pass or a fail. Instruments are always unchecked, and
    so is everything where the oracle is missing: a release archive does not ship it.
    """
    try:
        if str(_BENCH) not in sys.path:
            sys.path.append(str(_BENCH))
        import render_oracle
        x, bursts = render_oracle.test_signal(), render_oracle.test_signal("burst")
        (xi, y), (bx, by) = render_oracle.render_many(
            faust_code, [x, bursts], timeout=RENDER_TIMEOUT_S)
        result = render_oracle.apply_tail_gate(
            render_oracle.measure(xi, y), render_oracle.tail(bx, by))
    except (ImportError, OSError, RuntimeError, ValueError,
            subprocess.SubprocessError) as exc:
        return {"status": "unchecked", "why": [f"{type(exc).__name__}: {exc}"[:300]]}
    return {"status": "safe" if result.ok else "unsafe", "why": list(result.reasons)}


def _prefer(first: str, second: str) -> str | None:
    """The patch the oracle supports, or None when it cannot separate them."""
    if first == "unsafe" and second == "safe":
        return "second"
    if first == "safe" and second == "unsafe":
        return "first"
    return None


def generate_alternate(request: dict[str, Any],
                       generate: Callable[[dict], dict]) -> dict[str, Any]:
    first_code = request.get("faust_code")
    if not isinstance(first_code, str) or not first_code.strip():
        raise ValueError("alternate needs the first patch in 'faust_code'")
    first = providers.resolve_provider(request.get("provider"))
    provider = second_provider(first)
    # Not resolve_model's default: PLUGINFORGE_MODEL names a model for the FIRST provider.
    model = (os.environ.get("PLUGINFORGE_SECOND_MODEL")
             or providers.get_spec(provider).default_model)

    with ThreadPoolExecutor(max_workers=1) as pool:
        first_check = pool.submit(check_render, first_code)
        response = generate(dict(
            request, action="generate", provider=provider, model=model,
            budget=providers.Budget(total=BUDGET_S, per_attempt_cap=PER_ATTEMPT_S)))
        response.update({"action": "alternate", "provider": provider, "model": model})
        if response["success"]:
            checks = {"first": first_check.result(),
                      "second": check_render(response["faust_code"])}
            response["checks"] = checks
            response["prefer"] = _prefer(checks["first"]["status"],
                                         checks["second"]["status"])
    return response
