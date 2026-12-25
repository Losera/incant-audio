"""A second patch for the same prompt, from a different model (ADR-049 step 3).

The host asks for this after the first patch is already playing, so the first one never
waits. Both patches go through the render oracle and the response says what it found. The
oracle can tell a broken patch from a working one. It cannot tell which sounds better, so
two working patches are returned with no preference and the user chooses by ear. A second
patch that the oracle finds broken is not returned at all.
"""
from __future__ import annotations

import json
import os
import signal
import subprocess
import sys
import tempfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import Any, Callable

import providers

# The first patch is already playing, so this can take longer than a normal generation.
BUDGET_S = 240.0
PER_ATTEMPT_S = 110.0
CHECK_TIMEOUT_S = 60.0   # a normal check takes about 3
TOTAL_S = 290.0          # the host kills the request at 300 (CONTRACT.md)

_BENCH = Path(__file__).resolve().parent.parent / "bench"
_CHECKER = Path(__file__).resolve()


class NoSecondModel(ValueError):
    """There is no second model this prompt may be sent to."""


def second_model(first: str, configured: str = "") -> tuple[str, str]:
    """(provider, model) for the second patch.

    Privacy rule (ADR-049 decision 2): a local model is always allowed, and a cloud
    vendor only when the user names one, in PLUGINFORGE_SECOND_PROVIDER or in the
    plugin's config file (`configured`). The environment wins, but "off" in either
    place is final.
    """
    asked = [os.environ.get("PLUGINFORGE_SECOND_PROVIDER", "").strip(), configured.strip()]
    if {"off", "none", "0"} & {name.lower() for name in asked}:
        raise NoSecondModel("the second model is turned off")
    chosen = asked[0] or asked[1]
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
    model = (os.environ.get("PLUGINFORGE_SECOND_MODEL")
             or providers.get_spec(chosen).default_model)
    providers.assert_free(chosen, model)
    problem = providers.check_credentials(chosen)
    if problem:
        raise NoSecondModel(problem)
    return chosen, model


def _check(faust_code: str) -> dict[str, Any]:
    """Runs in its own process, started by check_render()."""
    sys.path.append(str(_BENCH))
    import render_oracle
    x, bursts = render_oracle.test_signal(), render_oracle.test_signal("burst")
    try:
        (xi, y), (bx, by) = render_oracle.render_many(
            faust_code, [x, bursts], timeout=CHECK_TIMEOUT_S)
    except render_oracle.PatchCrashed as exc:
        return {"status": "unsafe", "why": [str(exc)]}
    decay = render_oracle.tail(bx, by)
    result = render_oracle.apply_tail_gate(render_oracle.measure(xi, y), decay)
    if not result.ok:
        return {"status": "unsafe", "why": list(result.reasons)}
    if not decay.evaluated:
        return {"status": "unchecked", "why": [f"decay not checked: {decay.note}"]}
    return {"status": "safe", "why": []}


def check_render(faust_code: str, timeout: float = CHECK_TIMEOUT_S) -> dict[str, Any]:
    """{"status": "safe" | "unsafe" | "unchecked", "why": [...]}.

    Anything that stops the check from finishing is "unchecked", which is neither a pass
    nor a fail. Instruments always are, and so is everything where the oracle is missing:
    a release archive does not ship it.

    A separate process, because a patch can hang the C++ compiler or crash scipy, and
    because faust2sndfile starts children of its own. Killing the group ends them all. The
    host kills only this process, so the check also watches a pipe that closes with it.
    """
    def unchecked(why: str) -> dict[str, Any]:
        return {"status": "unchecked", "why": [why[:300]]}

    if timeout <= 0:
        return unchecked("no time left for the check")
    # Nothing is ever written to it, and only this process holds the end that matters.
    alive, ours = os.pipe()
    try:
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as scratch:
            try:
                child = subprocess.Popen(
                    [sys.executable, str(_CHECKER), str(alive), scratch], stdin=subprocess.PIPE,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, encoding="utf-8",
                    errors="replace", start_new_session=True, pass_fds=(alive,),
                    env={**os.environ, "TMPDIR": scratch})
            except OSError as exc:
                return unchecked(str(exc))
            try:
                out, err = child.communicate(faust_code, timeout=timeout)
            except subprocess.TimeoutExpired:
                os.killpg(child.pid, signal.SIGKILL)
                child.communicate()
                return unchecked(f"the check took longer than {timeout:.0f}s")
    finally:
        os.close(alive)
        os.close(ours)
    if child.returncode != 0:
        return unchecked((err.strip().splitlines() or ["the check crashed"])[-1])
    return json.loads(out.splitlines()[-1])


def generate_alternate(request: dict[str, Any],
                       generate: Callable[[dict], dict]) -> dict[str, Any]:
    first_code = request.get("faust_code")
    if not isinstance(first_code, str) or not first_code.strip():
        raise ValueError("alternate needs the first patch in 'faust_code'")
    if not request.get("provider"):
        # Guessing the default could send the prompt back to the model that wrote it.
        raise ValueError("alternate needs 'provider', the one that wrote the first patch")
    deadline = time.monotonic() + TOTAL_S
    # Not resolve_model's default: PLUGINFORGE_MODEL names a model for the FIRST provider.
    provider, model = second_model(providers.resolve_provider(request["provider"]),
                                   str(request.get("second_provider") or ""))

    with ThreadPoolExecutor(max_workers=1) as pool:
        first_check = pool.submit(check_render, first_code)
        response = generate(dict(
            request, action="generate", provider=provider, model=model,
            budget=providers.Budget(total=BUDGET_S, per_attempt_cap=PER_ATTEMPT_S)))
        response.update({"action": "alternate", "provider": provider, "model": model})
        if response["success"]:
            left = min(CHECK_TIMEOUT_S, deadline - time.monotonic())
            checks = {"first": first_check.result(),
                      "second": check_render(response["faust_code"], left)}
            response["checks"] = checks
            if checks["second"]["status"] == "unsafe":
                # Withheld, not flagged: the host cannot offer what it never receives.
                response.update({"success": False, "faust_code": None, "reason": "unsafe_patch",
                                 "error": "; ".join(checks["second"]["why"])})
            else:
                statuses = checks["first"]["status"], checks["second"]["status"]
                response["prefer"] = "second" if statuses == ("unsafe", "safe") else None
    return response


def _end_with(alive: int, scratch: str) -> None:
    os.read(alive, 1)   # returns when the process that started this one is gone
    try:
        # A new session, because the group ends here and the files can only go after that.
        subprocess.Popen(["sh", "-c", 'sleep 1; rm -rf -- "$1"', "sh", scratch],
                         start_new_session=True)
    finally:   # files left behind are better than a check that never ends
        os.killpg(0, signal.SIGKILL)


if __name__ == "__main__":
    threading.Thread(target=_end_with, args=(int(sys.argv[1]), sys.argv[2]), daemon=True).start()
    print(json.dumps(_check(sys.stdin.read())))
