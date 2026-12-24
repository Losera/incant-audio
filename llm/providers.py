#!/usr/bin/env python3
"""
Provider registry — the one place any PluginForge component gets an LLM callable.

Every call site (llm/generate.py, bench/run_benchmark.py, bench/run_efficacy_study.py,
bench/score_efficacy.py) used to build its own client inline. They now all go through
make_generator(). The registry itself is data: llm/providers.toml. Adding a provider that
speaks the OpenAI chat API is a new table there and no code.

Doctor CLI — costs nothing, model-list endpoints are not billed generations:

    python llm/providers.py --check all
    python llm/providers.py --check gemini

Free-only rule
--------------
`anthropic` is the only paid entry in the registry and is marked free=False. The
runnable entry points (each module's __main__, and the bench preflights) call
assert_free(), which refuses to proceed without PLUGINFORGE_ALLOW_PAID=1.

  SUBTLE: the guard lives in assert_free(), called from __main__ blocks — NOT inside
  make_generator(). Every path that can actually spend money is a CLI invocation (the
  plugin shells out to `generate.py --prompt`), so __main__ is complete coverage,
  while library functions stay drivable by unit tests that mock the transport.

Selection
---------
    PLUGINFORGE_PROVIDER   gemini | groq | openrouter | ollama | anthropic
    PLUGINFORGE_MODEL      override the registry's default model id
    PLUGINFORGE_ALLOW_PAID 1 to permit the paid provider
    PLUGINFORGE_MIN_INTERVAL  seconds to space calls apart (free-tier RPM caps)
    PLUGINFORGE_GENERATION_BUDGET  wall-clock seconds for ONE generation, all
                           attempts included (read by generate.py; default 100).
                           Must stay well under the host's subprocess cap — see
                           the Budget class and PF-019.
    PLUGINFORGE_OLLAMA_NUM_CTX  the ollama model's configured context, in
                           tokens (PF-060/PF-043). Only a DECLARATION for the
                           preflight admission math below — it does not itself
                           configure ollama's num_ctx; that still requires a
                           Modelfile (README.md "Known generation limitations").
                           Defaults to 16384, matching the repo's declared
                           default model qwen2.5-coder:7b-16k's own
                           `PARAMETER num_ctx 16384` (PF-043, fixed 2026-09-13
                           — verified live via `ollama show`).

generate.py loads PluginForge/.env before reading these, and juce::ChildProcess
inherits the environment, so setting PLUGINFORGE_PROVIDER in .env reaches the plugin
without a rebuild.
"""
import json
import math
import os
import re
import sys
import time
import tomllib
from dataclasses import dataclass, field
from pathlib import Path
from urllib.parse import urlsplit

import httpx

DEFAULT_PROVIDER = "groq"
# Falls back to a free provider, not "anthropic", so an unconfigured environment
# (no .env — a fresh clone, a fresh git worktree) is incapable of hitting the paid
# gate below. Was "anthropic" until 2026-08-19; that silently contradicted ADR-012's
# own "free-only by default" (`docs/decisions.md`), because "default" only meant
# "unless PLUGINFORGE_PROVIDER is set" — the unset case defaulted to paid.

# Output budget for one generation. THE single source of truth — llm/generate.py,
# bench/run_benchmark.py and bench/run_efficacy_study.py all read it from here.
#
# It was a bare 1024 written out separately at all three call sites until
# 2026-07-25. That is roughly 2,200 characters of punctuation-dense Faust, and the
# efficacy pilot walked straight into it: the longest generations measured 2,199
# and 2,210 chars, one ending mid-identifier ("chorusR(x) = x * 0.6 + de."). They
# were recorded as compile failures. docs/research/truncation-confound-HANDOFF-S1.md
#
# 4096 is not arbitrary: above the hidden-reasoning-token floor that made
# gemini-3.6-flash return 39 visible tokens at 1024, and below the groq admission
# ceiling described below.
#
# THE GROQ CEILING IS A RELATIONSHIP, NOT A NUMBER. Measured live 2026-07-28 on
# openai/gpt-oss-120b: groq admits a request only when
#
#     prompt_tokens + max_tokens <= 8000        (the TPM limit)
#
# and rejects with a NON-RETRYABLE 413 "Request too large" when it does not. The
# boundary is exact — at prompt_tokens=3283, max_tokens=4717 passes this check and
# 4718 returns 413. An earlier note here said "~7500", which was the symptom
# observed under a shorter prompt, recorded as if it were a property of the model.
#
# So the headroom moves whenever the system prompt does, and right now it is thin:
#
#     3283 (llm/prompts/system_prompt.txt) + 4096 = 7379 of 8000  ->  92% used
#
# 621 tokens of slack — 18.9% of the prompt. 48% of that prompt is the stdlib block
# generated from the installed /usr/share/faust/*.lib by tools/gen_stdlib_block.py,
# so the BLOCK would have to grow by roughly 39% to move the whole file 19% and take
# groq from working to a hard 413 on every request — an outage on the volume
# provider, triggered by upgrading an unrelated dependency.
#
# (Growth-of-the-block and growth-of-the-file differ by more than 2x here; an
# earlier version of this comment conflated them and said "~19% block growth".)
#
# 621 IS THE RAW SLACK, NOT THE BUDGET YOU MAY SPEND. The guard applies a
# SAFETY_FACTOR of 1.05 to its token estimate, so it trips at 457 tokens of slack,
# not 621. Anyone planning a prompt edit against 621 will be surprised by a red test
# at about 1,270 characters. 457 binds; 621 is what the server would actually allow
# if the estimate were exact, and it deliberately is not.
#     python tests/test_prompt_headroom.py     # prints the live number
#
# This sum is now guarded by tests/test_prompt_headroom.py rather than by this
# comment, because a comment cannot fail. Anything that grows the prompt will trip
# that test before it reaches production.
#
# ProviderSpec.min_max_tokens raises whatever a caller asks for (see
# make_generator), so a spec floored at 4096 rescues a caller that asks for less.
# Do NOT rely on that: the original bug was precisely a spec — anthropic — whose
# floor was 0 while every recorded benchmark ran through it. Both layers say 4096
# now, and tests/test_truncation_detection.py asserts they agree.
MAX_OUTPUT_TOKENS = 4096

# ── Token estimation for the groq admission rule (A6) ────────────────────────
# Moved here from tests/test_prompt_headroom.py 2026-08-04 so the runtime
# preflight decision (preflight_prior_source, called from generate_json before
# a refine request goes out) and the CI guard read the same calibration and
# cannot silently drift apart. Full derivation, the exact 413 behaviour this
# exists to catch, and what it does NOT catch: tests/test_prompt_headroom.py.

# Measured live 2026-08-04 against groq openai/gpt-oss-120b via
# tools/measure_prompt_tokens.py: usage.prompt_tokens for llm/prompts/
# system_prompt.txt (this exact char count) plus a short user message.
CALIBRATION_CHARS = 11992
CALIBRATION_PROMPT_TOKENS = 3522

# The estimate is scaled up by this much before being used for a real decision.
# Punctuation-dense Faust with dotted identifiers (ba.linear2log) tokenizes
# worse than the prose this ratio was calibrated across; firing slightly early
# is useful, firing slightly late is not.
SAFETY_FACTOR = 1.05


# PF-081: Faust source and compiler stderr tokenize far denser than the prose the
# calibration sample is made of. Measured 2026-12-23 with the o200k tokenizer over
# 2,221 programs recorded under bench/results: median 0.407 tokens/char, p99 0.494,
# max 0.541, against 0.293 for the system prompt. Pricing a program at the prose
# rate admitted retries groq would refuse with a 413 that ends the generation.
DENSE_TOKENS_PER_CHAR = 0.50


def _env_tokens(name: str) -> int | None:
    """A token limit from the environment. A bad value must not stop the other providers."""
    value = os.environ.get(name, "").strip()
    if not value:
        return None
    if value.isdecimal() and int(value) > 0:
        return int(value)
    print(f"[providers] ignoring {name}={value!r}: expected a number of tokens, such as 16384",
          file=sys.stderr)
    return None


def estimate_tokens(text: str) -> int:
    """Calibrated linear estimate of what groq will count `text` as.

    Exact at the calibration point by construction; pessimistic by
    SAFETY_FACTOR everywhere else. Deliberately NOT a general tokenizer — only
    meaningful for text of roughly the same character (system prompt plus
    Faust source) as the calibration sample.
    """
    ratio = CALIBRATION_PROMPT_TOKENS / CALIBRATION_CHARS
    return int(len(text) * ratio * SAFETY_FACTOR)


def request_budget(provider: str | None = None,
                   max_output_tokens: int = MAX_OUTPUT_TOKENS) -> int:
    """Prompt tokens admitted for `provider`'s ONE request, after reserving output.

    PF-060: `provider=None` reproduces the pre-fix behavior exactly — the groq
    figure, unconditionally — because that was every caller's behavior before
    this function existed (preflight_prior_source() was called with no provider
    argument at all). An unregistered/typo'd provider name, or a registered
    provider with request_token_budget left at its None default (not yet
    measured), falls back the same way: conservative, not an exception, because
    this sits on the admission path and a KeyError here would turn "I don't have
    a number for X" into a hard crash instead of a refusal the caller already
    knows how to handle.
    """
    budget = GROQ_TPM_LIMIT
    if provider is not None:
        try:
            spec = get_spec(provider)
        except ValueError:
            spec = None
        if spec is not None and spec.request_token_budget is not None:
            budget = spec.request_token_budget
    return budget - max_output_tokens


def request_ceiling(max_output_tokens: int = MAX_OUTPUT_TOKENS,
                    provider: str | None = None) -> int:
    """Prompt tokens (system + user) `provider` will admit, at this max_output_tokens.

    PF-060: `provider` is trailing and defaulted so every existing positional
    call site (there were two, both 1-arg) keeps meaning exactly what it meant
    before — groq's figure. See request_budget() for the resolution order.
    """
    return request_budget(provider, max_output_tokens)


def headroom_tokens(text: str, max_output_tokens: int = MAX_OUTPUT_TOKENS,
                    provider: str | None = None) -> int:
    """Slack before `provider` refuses `text` as the prompt. May be negative.

    PF-060: same trailing-defaulted `provider` as request_ceiling(), same reason.
    """
    return request_ceiling(max_output_tokens, provider) - estimate_tokens(text)


def preflight_prior_source(system_prompt: str, content_with_prior_source: str,
                           max_output_tokens: int = MAX_OUTPUT_TOKENS,
                           provider: str | None = None, *,
                           dense_text: str = "") -> bool:
    """True if system_prompt + content_with_prior_source fits `provider`'s admission rule.

    `dense_text` names the part of the content that is code or compiler output; it
    is priced at DENSE_TOKENS_PER_CHAR instead of the prose rate.

    Called by generate_json before the retry loop starts. When this is False the
    caller drops prior_source entirely and marks the response
    prior_source_dropped — never truncated, the same "a half program teaches a
    syntax error the user didn't make" reasoning _TRUNCATION_HINT already applies
    in the other direction (llm/generate.py).

    PF-060: before this parameter existed, this function silently applied groq's
    rate limit to every provider — reproduced live 2026-08-13 by replaying the
    trial's actual refused payload (logs/prompts.jsonl ts:2026-08-13T23:06:23Z's
    2,043-char faust_code) through generate_json() with provider="ollama" and
    provider="gemini": both refused identically at attempts=0, 0.00s, no network
    call, even though ollama's declared context (16,384 in that run's Modelfile)
    and gemini's (1,048,576, measured live — see its ProviderSpec comment) both
    comfortably exceed the payload's ~4,497 estimated tokens. `provider=None`
    (every pre-existing call site) still applies the old groq-only rule exactly,
    so Groq's measured behavior does not change.
    """
    dense_extra = max(0, math.ceil(len(dense_text) * DENSE_TOKENS_PER_CHAR)
                      - estimate_tokens(dense_text))
    return headroom_tokens(system_prompt + content_with_prior_source,
                           max_output_tokens, provider) > dense_extra

# Free-tier request budgets as advertised 2026-07; they move, and every provider
# below rate-limits by account age/region. Treat as ordering hints, not contracts.
#
# _HTTP_TIMEOUT is the per-POST ceiling used ONLY when no Budget is supplied
# (library/test callers). Every path that can reach a user — generate.py, and so
# the plugin — passes a Budget, and the effective timeout is then
# min(Budget.per_attempt_cap, Budget.remaining()). See the Budget docstring for
# why that distinction is the whole of PF-019.
_HTTP_TIMEOUT = 120.0
_MAX_BACKOFF_TRIES = 5

# A retry is only worth sleeping for if enough budget remains afterwards to
# actually make the request. Below this, give up and report typed exhaustion
# rather than sleeping into a kill.
_MIN_USEFUL_REQUEST_S = 5.0


class PaidProviderError(RuntimeError):
    """Raised by assert_free() when a paid provider is selected without opt-in."""


class BudgetExhausted(RuntimeError):
    """The generation's wall-clock budget ran out. Maps to reason="timeout"."""


class RateLimited(RuntimeError):
    """The provider throttled us and the budget cannot absorb the wait.

    Distinct from BudgetExhausted because the user-facing advice differs: wait and
    retry (rate_limited) versus something is stalled (timeout). Maps to
    reason="rate_limited" in the ADR-011 response.
    """

    def __init__(self, message: str, retry_after: float | None = None):
        super().__init__(message)
        # The provider's own stated wait, in seconds. None only if a future
        # raise site forgets to set it -- both current sites do. Threaded
        # into generate.py's failure dict and from there into
        # PromptPanel::statusForReason(), so "rate limited" becomes "try
        # again in 37s" instead of a dead end. Added 2026-08-13 after
        # logs/prompts.jsonl showed three real generations failing with
        # exactly this reason and no actionable next step for the user.
        self.retry_after = retry_after


class QuotaExhausted(RateLimited):
    """A provider quota whose reset is materially longer than an interactive retry.

    A RateLimited subtype so old callers keep their existing handling, while a
    caller that cares can distinguish a daily allocation from a short RPM
    throttle and route to an explicitly-approved fallback immediately instead of
    waiting out an hours-long Retry-After.
    """

    def __init__(self, message: str, retry_after: float | None = None,
                 scope: str = "daily"):
        super().__init__(message, retry_after)
        self.scope = scope


class ProviderUnavailable(RuntimeError):
    """A retryable transport/server failure that survived bounded backoff."""


class OutputTruncated(RuntimeError):
    """The model hit its output cap mid-program. Maps to reason="truncated".

    WHY THIS EXISTS. Nothing in this pipeline used to read finish_reason /
    stop_reason — grep confirmed not one adapter inspected it — and the truncated
    body was deliberately passed through (strip_code_fences even advertised
    "a truncated response still yields its code"). So a cut-off program reached
    `faust`, which reported `syntax error, unexpected $end` — bison's $end IS the
    EOF token, i.e. "the parser ran out of input" — and generate.py fed that raw
    stderr back with "Your previous output had this compiler error - fix it". The
    model, told it made a syntax error it did not make, wrote another program of
    the same length, which truncated again. Three attempts, three guaranteed
    failures, the full request budget spent.

    Evidence (bench/results/efficacy/pilot_20260720.json, reproduced 2026-07-25):
    failed generations average 1447 chars, successful ones 581; the longest sit at
    ~2200 chars, exactly where a 1024-token cap on punctuation-dense Faust bites.
    The anthropic spec — which produced every recorded benchmark and efficacy
    number — had min_max_tokens=0, so those runs executed at a raw 1024 cap.

    Credit: identified by the parallel research session, docs/research/
    truncation-confound-HANDOFF-S1.md. Every claim in it was re-verified here
    before this code was written.
    """


@dataclass
class Budget:
    """Wall-clock budget shared by every HTTP attempt inside ONE generation.

    PF-019, found by the 2026-07-24 P6 listening battery: prompts #11-#14 failed
    consecutively with "LLM subprocess timed out after 120s and was killed", and
    #14 — the robustness test that must never hang — hung. Root cause was a budget
    collision, not a slow provider:

      * the httpx per-POST timeout was 120.0s (this module), and
      * the C++ subprocess cap was ALSO 120s (host/Source/PromptPanel.cpp), and
      * generate.py makes up to 3 attempts, each fanning to <=5 backoff tries.

    So a single stalled or 429'd POST consumed the entire outer budget, the host
    killed the child before any retry finished, and the user got a frozen UI and
    an untyped error instead of the structured ADR-011 JSON generate.py was about
    to produce.

    A Budget makes the deadline explicit and *shared* rather than per-request:

      * every POST is issued with min(per_attempt_cap, remaining()) — so three
        attempts fit inside the total by construction;
      * a backoff sleep that would overrun the deadline is REFUSED, and raises a
        typed exception, instead of being slept through into a kill;
      * pacing never sleeps past the deadline either.

    SUBTLE: `budget` is optional everywhere and None means "old behaviour,
    unbounded". That is deliberate — the 240 pre-existing tests drive
    _post_with_backoff/_call_with_retry/_pace with their original signatures, and
    keeping them untouched is this change's acceptance gate. Every path that can
    reach a user passes a real Budget; see generate.py's generate_json().
    """

    total: float
    per_attempt_cap: float = 30.0
    # Light default pacing (PF-019 measure 4). Free tiers cap RPM, and a run that
    # never spaces its calls spends its budget on Retry-After sleeps.
    min_interval: float = 1.0
    started: float = field(default_factory=time.monotonic)

    def remaining(self) -> float:
        return self.total - (time.monotonic() - self.started)

    def expired(self) -> bool:
        return self.remaining() <= 0.0

    def request_timeout(self) -> float:
        """Timeout for the next HTTP request. Never negative, never over the cap."""
        return max(1.0, min(self.per_attempt_cap, self.remaining()))

    def can_sleep(self, seconds: float) -> bool:
        """True when sleeping this long still leaves room to make the request."""
        return seconds + _MIN_USEFUL_REQUEST_S <= self.remaining()


def _budget_timeout(budget) -> float:
    return _HTTP_TIMEOUT if budget is None else budget.request_timeout()


@dataclass(frozen=True)
class ProviderSpec:
    name: str
    kind: str                      # "anthropic" | "gemini" | "openai_compat"
    default_model: str
    env_var: str | None = None     # None → no credential needed (local ollama)
    base_url: str | None = None    # openai_compat only
    strip_fences: bool = True
    free: bool = False
    free_model_suffix: str = ""    # set when one provider sells both free and paid models
    prompt_use: str = "unknown"    # "local" | "may_train" | "unknown"
    signup_url: str = ""
    notes: str = ""
    # Models that reject a `temperature` parameter outright (400). Prefix match.
    no_temperature_models: tuple[str, ...] = field(default_factory=tuple)
    # Floor applied to the caller's max_tokens. Reasoning models bill hidden
    # thinking tokens against the SAME cap, so a caller asking for "1024 tokens of
    # Faust" needs a bigger raw budget to actually receive it. Measured 2026-07-21
    # on gemini-3.6-flash: max_output_tokens=1024 → finish=MAX_TOKENS, 981 thinking
    # tokens, 39 visible tokens, output truncated mid-sentence. At 4096 → finish=STOP,
    # 1016 thinking + 164 visible, valid Faust.
    min_max_tokens: int = 0

    # PF-060: total tokens admitted for ONE request (prompt + max output), used by
    # preflight_prior_source()/request_budget() to decide whether a refine's prior
    # source fits. Deliberately unifies two different kinds of limit:
    #   groq   -> a measured TPM RATE limit (GROQ_TPM_LIMIT), not a context window.
    #   others -> the model's actual input context window.
    # They are unified because the admission QUESTION is the same in both cases —
    # "does prompt + output fit in one request" — even though what backs the
    # number differs. Dossier docs/research/plugin-evolution-ui-provider-
    # architecture-2026-08-13.md §4.5 point 5 is right that a product-grade
    # version must tell rate limits and context windows apart (e.g. to give a
    # useful message when the ceiling is a per-minute quota vs. a hard input cap);
    # this field is the narrow fix for PF-060, not that product.
    # None = not yet measured for this provider -> request_budget() falls back to
    # the conservative groq figure, i.e. today's behavior, unchanged.
    request_token_budget: int | None = None


PROVIDERS_FILE = Path(__file__).resolve().parent / "providers.toml"

_KINDS = ("anthropic", "gemini", "openai_compat")
_PROMPT_USES = ("local", "may_train", "unknown")
_LOCAL_HOSTS = ("localhost", "127.0.0.1", "::1")


class ProviderFileError(ValueError):
    """providers.toml says something the loader cannot trust."""


def _spec_from(name: str, table: dict) -> ProviderSpec:
    def fail(why: str):
        raise ProviderFileError(f"{PROVIDERS_FILE.name}: [{name}] {why}")

    if not isinstance(table, dict):
        fail("is not a table")
    table = dict(table)
    budget_env = table.pop("request_token_budget_env", None)
    types = {"kind": str, "default_model": str, "env_var": str, "base_url": str,
             "strip_fences": bool, "free": bool, "free_model_suffix": str,
             "prompt_use": str, "signup_url": str, "notes": str, "no_temperature_models": list, "min_max_tokens": int,
             "request_token_budget": int}
    for key, value in table.items():
        if key not in types:
            fail(f"has an unknown key {key!r}")
        if type(value) is not types[key]:  # exact: True must not pass as an int
            fail(f"{key} must be {types[key].__name__}, not {value!r}")
    # `free` and `prompt_use` have no default: a forgotten one must not read as safe.
    for key in ("kind", "default_model", "free", "prompt_use"):
        if key not in table:
            fail(f"is missing {key}")
    if not table["default_model"]:
        fail("default_model is empty")
    if table["kind"] not in _KINDS:
        fail(f"kind must be one of {_KINDS}")
    if table["prompt_use"] not in _PROMPT_USES:
        fail(f"prompt_use must be one of {_PROMPT_USES}")
    host = None
    if table["kind"] == "openai_compat":
        url = urlsplit(table.get("base_url", ""))
        host = url.hostname
        if not host or not (url.scheme == "https"
                            or url.scheme == "http" and host in _LOCAL_HOSTS):
            fail("needs a base_url that is https, or http on this machine")
    if table["prompt_use"] == "local" and host not in _LOCAL_HOSTS:
        fail("prompt_use is 'local' but its base_url is not on this machine")
    if table["kind"] == "anthropic" and table["free"]:
        fail("says it is free, but the Anthropic API is paid")
    if table["prompt_use"] != "local" and not table.get("env_var"):
        fail("needs env_var, the name of its API key (only a local provider has none)")
    for key in ("min_max_tokens", "request_token_budget"):
        if key in table and table[key] <= 0:
            fail(f"{key} must be above 0")
    if budget_env is not None:
        if type(budget_env) is not str:
            fail("request_token_budget_env must be str")
        if limit := _env_tokens(budget_env):
            table["request_token_budget"] = limit
    table["no_temperature_models"] = tuple(table.get("no_temperature_models", ()))
    return ProviderSpec(name=name, **table)


def load_providers(path: Path = PROVIDERS_FILE) -> dict[str, ProviderSpec]:
    with path.open("rb") as fh:
        return {name: _spec_from(name, table) for name, table in tomllib.load(fh).items()}


PROVIDERS: dict[str, ProviderSpec] = load_providers()

# The smallest limit, and so the fallback for a provider nobody has measured.
GROQ_TPM_LIMIT = PROVIDERS["groq"].request_token_budget


# ── Selection ─────────────────────────────────────────────────────────────────

def get_spec(provider: str) -> ProviderSpec:
    try:
        return PROVIDERS[provider]
    except KeyError:
        known = ", ".join(sorted(PROVIDERS))
        raise ValueError(f"Unknown provider: {provider!r} (known: {known})") from None


def resolve_provider(explicit: str | None = None) -> str:
    """explicit argument > PLUGINFORGE_PROVIDER > DEFAULT_PROVIDER."""
    name = explicit or os.environ.get("PLUGINFORGE_PROVIDER") or DEFAULT_PROVIDER
    name = name.strip()
    get_spec(name)  # validate eagerly so a typo fails at selection, not mid-run
    return name


def resolve_model(provider: str, explicit: str | None = None) -> str:
    """explicit argument > PLUGINFORGE_MODEL > the registry default."""
    return explicit or os.environ.get("PLUGINFORGE_MODEL") or get_spec(provider).default_model


def supports_temperature(provider: str, model: str) -> bool:
    return not any(model.startswith(p) for p in get_spec(provider).no_temperature_models)


def check_credentials(provider: str) -> str | None:
    """Returns an error message, or None when the provider is usable.

    Providers with env_var=None (local ollama) always pass — there is no key.
    """
    spec = get_spec(provider)
    if spec.env_var is None:
        return None
    if not os.environ.get(spec.env_var):
        return (f"{spec.env_var} is not set — add it to PluginForge/.env "
                f"(get a key at {spec.signup_url})")
    return None


def assert_free(provider: str, model: str | None = None) -> None:
    """Enforce the free-only rule. Called from runnable entry points only."""
    spec = get_spec(provider)
    if os.environ.get("PLUGINFORGE_ALLOW_PAID") == "1":
        return
    model = resolve_model(provider, model)
    if spec.free and not model.endswith(spec.free_model_suffix):
        raise PaidProviderError(
            f"{model!r} on {provider} is a paid model and PluginForge is configured "
            f"free-only. Use one whose name ends in {spec.free_model_suffix!r}, or set "
            "PLUGINFORGE_ALLOW_PAID=1 to override.")
    if spec.free:
        return
    free_names = ", ".join(sorted(n for n, s in PROVIDERS.items() if s.free))
    raise PaidProviderError(
        f"Provider {provider!r} is a paid API and PluginForge is configured free-only. "
        f"Set PLUGINFORGE_PROVIDER in PluginForge/.env to one of: {free_names} "
        f"(see llm/README.md), or set PLUGINFORGE_ALLOW_PAID=1 to override."
    )


# ── Response cleanup ──────────────────────────────────────────────────────────

def strip_code_fences(text: str) -> str:
    """Return the first fenced code block's body, or the text unchanged.

    Open-weight models (llama/qwen/deepseek) habitually wrap output in ```faust
    fences, which fails `faust -lang cpp` on line 1. The tuned system prompts
    forbid this, but they are HUMAN-OWNED product IP (COLLABORATION.md §1), so the
    cleanup belongs here rather than in a prompt edit.

    Tolerates a missing closing fence. NOTE that this is no longer the truncation
    story it used to be: a response cut off at the output cap is now detected in
    the adapter and raised as OutputTruncated before it ever reaches here. This
    tolerance covers a model that simply forgot the closing fence, not one that
    ran out of budget mid-program.
    """
    stripped = text.strip()
    if "```" not in stripped:
        return stripped

    after_open = stripped.split("```", 1)[1]
    # Drop the info string ("faust", "cpp", "") on the remainder of the fence line.
    body = after_open.split("\n", 1)[1] if "\n" in after_open else ""
    body = body.split("```", 1)[0].strip()

    # Never let a parsing quirk turn a real response into an empty string.
    return body or stripped


# ── Token usage ───────────────────────────────────────────────────────────────

# What each answered request really cost, as the provider reported it. Until this
# existed the only token numbers here were estimates, and nothing could show
# whether a provider's prompt cache was working.
USAGE: list[dict] = []


def _obj(data, key) -> dict:
    """data[key] when it is an object, else {}: odd usage must not cost a patch."""
    value = data.get(key) if isinstance(data, dict) else None
    return value if isinstance(value, dict) else {}


def _record_usage(spec, model, *, prompt=None, cached=None, output=None, reasoning=None):
    """Append one request's token counts. A count the provider omits is None, never 0."""
    def count(value):
        return value if type(value) is int else None

    USAGE.append({"provider": spec.name, "model": model,
                  "prompt_tokens": count(prompt), "cached_tokens": count(cached),
                  "output_tokens": count(output), "reasoning_tokens": count(reasoning)})


# ── Adapters ──────────────────────────────────────────────────────────────────

_anthropic_client = None


def anthropic_client():
    """Process-wide anthropic client.

    SUBTLE: llm/generate.py binds its module-level `client` to this same object, so
    tests that patch generate.client.messages.create still intercept calls made
    through this module (anthropic's `.messages` is a cached_property, so the
    Messages instance is identical across accesses).
    """
    global _anthropic_client
    if _anthropic_client is None:
        import anthropic
        _anthropic_client = anthropic.Anthropic()
    return _anthropic_client


def _make_anthropic(spec, model, system_prompt, temperature, max_tokens, budget=None):
    client = anthropic_client()

    def generate(user_message: str) -> str:
        kwargs = {
            "model": model,
            "max_tokens": max_tokens,
            "system": system_prompt,
            "messages": [{"role": "user", "content": user_message}],
        }
        if temperature is not None:
            kwargs["temperature"] = temperature
        response = client.messages.create(**kwargs)
        usage = getattr(response, "usage", None)
        _record_usage(spec, model,
                      prompt=getattr(usage, "input_tokens", None),
                      cached=getattr(usage, "cache_read_input_tokens", None),
                      output=getattr(usage, "output_tokens", None))
        # anthropic signals the output cap as stop_reason == "max_tokens"
        # (messages API). Raise rather than return a half-written program.
        if getattr(response, "stop_reason", None) == "max_tokens":
            raise OutputTruncated(
                f"{model} hit its {max_tokens}-token output cap mid-program")
        return response.content[0].text.strip()

    return _call_with_retry(generate, budget)


def _make_gemini(spec, model, system_prompt, temperature, max_tokens, budget=None):
    # Lifted from bench/run_benchmark.py's gen_gemini (2026-07 vintage, working).
    from google import genai as gai
    from google.genai import types as gai_types

    client = gai.Client(api_key=os.environ.get(spec.env_var, ""))
    config_kwargs = {
        "system_instruction": system_prompt,
        "max_output_tokens": max_tokens,
    }
    if temperature is not None:
        config_kwargs["temperature"] = temperature

    def generate(user_message: str) -> str:
        if budget is not None:
            # In milliseconds. By default the SDK waits forever, so one stalled call would
            # outlive the budget. All that is left rather than the per-attempt cap, because
            # a thinking model can use it. The API refuses a deadline under 10 s.
            config_kwargs["http_options"] = gai_types.HttpOptions(
                timeout=int(max(10.0, budget.remaining() + 1.0) * 1000))
        try:
            response = client.models.generate_content(
                model=model,
                contents=user_message,
                config=gai_types.GenerateContentConfig(**config_kwargs),
            )
        except Exception as exc:
            if budget is not None and budget.expired():
                raise BudgetExhausted(f"{model} did not answer in time") from exc
            raise
        usage = getattr(response, "usage_metadata", None)
        _record_usage(spec, model,
                      prompt=getattr(usage, "prompt_token_count", None),
                      cached=getattr(usage, "cached_content_token_count", None),
                      output=getattr(usage, "candidates_token_count", None),
                      reasoning=getattr(usage, "thoughts_token_count", None))
        # google-genai reports the cap as candidates[0].finish_reason MAX_TOKENS.
        # The enum stringifies with a class prefix, so match on the name.
        for candidate in (getattr(response, "candidates", None) or []):
            if "MAX_TOKENS" in str(getattr(candidate, "finish_reason", "")):
                raise OutputTruncated(
                    f"{model} hit its {max_tokens}-token output cap mid-program")
        return (response.text or "").strip()

    return _call_with_retry(generate, budget)


def _make_openai_compat(spec, model, system_prompt, temperature, max_tokens, budget=None):
    """Serves groq, openrouter and ollama — all three speak /chat/completions."""
    api_key = os.environ.get(spec.env_var, "") if spec.env_var else "local"
    url = f"{spec.base_url}/chat/completions"
    headers = {"Authorization": f"Bearer {api_key}", "Content-Type": "application/json"}

    def generate(user_message: str) -> str:
        payload = {
            "model": model,
            "max_tokens": max_tokens,
            "messages": [
                {"role": "system", "content": system_prompt},
                {"role": "user", "content": user_message},
            ],
        }
        if temperature is not None:
            payload["temperature"] = temperature
        data = _post_with_backoff(url, headers, payload, budget)
        usage = _obj(data, "usage")
        _record_usage(spec, model,
                      prompt=usage.get("prompt_tokens"),
                      cached=_obj(usage, "prompt_tokens_details").get("cached_tokens"),
                      output=usage.get("completion_tokens"),
                      reasoning=_obj(usage, "completion_tokens_details").get("reasoning_tokens"))
        try:
            choice = data["choices"][0]
            # OpenAI-compatible servers (groq/openrouter/ollama) all report the
            # output cap as finish_reason == "length".
            if choice.get("finish_reason") == "length":
                raise OutputTruncated(
                    f"{model} hit its {max_tokens}-token output cap mid-program")
            return (choice["message"]["content"] or "").strip()
        except (KeyError, IndexError, TypeError) as exc:
            raise RuntimeError(
                f"{spec.name}: unexpected response shape: {json.dumps(data)[:300]}"
            ) from exc

    return generate


_ADAPTERS = {
    "anthropic": _make_anthropic,
    "gemini": _make_gemini,
    "openai_compat": _make_openai_compat,
}


# ── Transport: backoff + free-tier pacing ─────────────────────────────────────

_last_call_at = 0.0


def _pace(budget=None) -> None:
    """Space calls by PLUGINFORGE_MIN_INTERVAL seconds — free tiers cap RPM.

    PF-019 asked for "light default pacing": sustained clicking drove groq into
    rate-limit state with zero spacing, and the resulting Retry-After sleeps were
    what actually burned the budget. That default lives on Budget.min_interval
    (1.0s) rather than here, deliberately — this function's contract is "0 unless
    PLUGINFORGE_MIN_INTERVAL says otherwise", the pre-existing tests pin it, and
    pacing a *library* call the caller did not ask to pace would be a surprise.
    The product path always carries a Budget and therefore always paces.

    An explicit PLUGINFORGE_MIN_INTERVAL still wins over the Budget default, so
    the bench harnesses' existing env-based pacing is unaffected.

    With a Budget, the sleep is clamped to the remaining time — pacing must never
    be the thing that pushes a run past its own deadline.
    """
    global _last_call_at
    default = "0" if budget is None else str(budget.min_interval)
    try:
        interval = float(os.environ.get("PLUGINFORGE_MIN_INTERVAL", default))
    except ValueError:
        interval = 0.0
    if interval > 0:
        wait = interval - (time.monotonic() - _last_call_at)
        if budget is not None:
            wait = min(wait, max(0.0, budget.remaining()))
        if wait > 0:
            time.sleep(wait)
    _last_call_at = time.monotonic()


def _retry_after_seconds(response, attempt: int) -> float:
    header = response.headers.get("Retry-After") if response is not None else None
    if header:
        try:
            return float(header)
        except ValueError:
            pass
    return min(2.0 ** attempt, 60.0)


# Both forms Google returns: "'retryDelay': '54s'" and "Please retry in 54.0051s".
_RETRY_HINT_RE = re.compile(r"(?:retryDelay['\"]?[:=]\s*['\"]?|retry in\s+)(\d+(?:\.\d+)?)s")

# Word-bounded so a status code can't false-match inside an unrelated number
# ("max_tokens: 1500" must not read as a 500).
_RETRYABLE_STATUS_RE = re.compile(r"\b(429|500|502|503|504)\b")
_RETRYABLE_PHRASES = ("resource_exhausted", "rate limit", "rate_limit", "quota",
                      "overloaded", "retrydelay", "retry in", "try again",
                      "timeout", "temporarily unavailable")


# A *daily* quota is not worth retrying: the server still sends a ~60s retryDelay,
# but the window doesn't reopen for hours. Measured 2026-07-21 — Gemini's free tier
# returned quotaId "GenerateRequestsPerDayPerProjectPerModel-FreeTier", quotaValue 20,
# alongside retryDelay '58s'. Honoring that hint burns five minutes to fail anyway.
_DAILY_QUOTA_MARKERS = ("perday", "per day", "requests per day", "daily limit",
                        "daily quota")


def _is_daily_quota(exc: BaseException) -> bool:
    lowered = str(exc).lower().replace("-", "")
    return any(marker in lowered for marker in _DAILY_QUOTA_MARKERS)


def _is_retryable(exc: BaseException) -> bool:
    text = str(exc)
    if _is_daily_quota(exc):
        return False
    if _RETRYABLE_STATUS_RE.search(text):
        return True
    lowered = text.lower()
    # A server that tells us WHEN to retry is by definition telling us to retry.
    return any(phrase in lowered for phrase in _RETRYABLE_PHRASES)


def _call_with_retry(call, budget=None):
    """Wrap an SDK call with the same backoff the raw-HTTP path gets.

    The google-genai and anthropic SDKs raise typed exceptions rather than
    returning a status code, so _post_with_backoff can't cover them. Free tiers
    throttle hard (Gemini: 5 requests/minute/model, measured 2026-07-21), which
    makes this load-bearing for any multi-prompt run, not a nicety.

    PF-019: with a Budget, a backoff sleep that would overrun the deadline raises
    RateLimited immediately rather than being slept through. Sleeping 58s into a
    kill produces no information; the typed exception produces a reason string the
    user can act on.
    """
    def wrapped(*args, **kwargs):
        for attempt in range(_MAX_BACKOFF_TRIES):
            if budget is not None and budget.expired():
                raise BudgetExhausted(
                    f"generation budget of {budget.total:.0f}s exhausted before "
                    f"attempt {attempt + 1}")
            _pace(budget)
            try:
                return call(*args, **kwargs)
            except Exception as exc:  # noqa: BLE001 — re-raised below if not retryable
                if _is_daily_quota(exc):
                    hint = _RETRY_HINT_RE.search(str(exc))
                    delay = float(hint.group(1)) + 1.0 if hint else None
                    raise QuotaExhausted(str(exc), retry_after=delay) from exc
                if not _is_retryable(exc):
                    raise
                if attempt == _MAX_BACKOFF_TRIES - 1:
                    raise ProviderUnavailable(
                        f"provider remained unavailable after {_MAX_BACKOFF_TRIES} "
                        f"attempts: {exc}") from exc
                hint = _RETRY_HINT_RE.search(str(exc))
                # +1s: the server's own hint is the earliest permissible moment.
                delay = float(hint.group(1)) + 1.0 if hint else min(2.0 ** attempt, 60.0)
                if budget is not None and not budget.can_sleep(delay):
                    raise RateLimited(
                        f"provider asked us to wait {delay:.0f}s but only "
                        f"{max(0.0, budget.remaining()):.0f}s of budget remains",
                        retry_after=delay,
                    ) from exc
                time.sleep(delay)
        raise AssertionError("unreachable")  # pragma: no cover

    return wrapped


def _post_with_backoff(url: str, headers: dict, payload: dict, budget=None) -> dict:
    """POST with exponential backoff on 429/5xx. Free tiers throttle aggressively.

    PF-019: the request timeout is min(per_attempt_cap, remaining) when a Budget
    is supplied, so N attempts fit inside the total by construction instead of the
    first one being able to consume all of it.
    """
    last_error = ""
    for attempt in range(_MAX_BACKOFF_TRIES):
        if budget is not None and budget.expired():
            raise BudgetExhausted(
                f"generation budget of {budget.total:.0f}s exhausted — last error: "
                f"{last_error or 'none'}")
        _pace(budget)
        try:
            response = httpx.post(url, headers=headers, json=payload,
                                  timeout=_budget_timeout(budget))
        except httpx.RequestError as exc:
            last_error = f"{type(exc).__name__}: {exc}"
            delay = min(2.0 ** attempt, 30.0)
            if budget is not None and not budget.can_sleep(delay):
                raise BudgetExhausted(
                    f"request kept failing and the budget cannot absorb another "
                    f"retry — last error: {last_error}") from exc
            time.sleep(delay)
            continue

        if response.status_code == 200:
            return response.json()

        last_error = f"HTTP {response.status_code}: {response.text[:300]}"
        if response.status_code == 429 or response.status_code >= 500:
            if attempt < _MAX_BACKOFF_TRIES - 1:
                delay = _retry_after_seconds(response, attempt)
                if response.status_code == 429 and _is_daily_quota(RuntimeError(response.text)):
                    raise QuotaExhausted(
                        f"provider daily quota is exhausted; reset in about "
                        f"{delay:.0f}s — {last_error}",
                        retry_after=delay,
                    )
                if budget is not None and not budget.can_sleep(delay):
                    # Distinguish throttling from a stall: the advice differs.
                    # RateLimited takes retry_after too, BudgetExhausted's
                    # __init__ is the plain RuntimeError one -- can't share
                    # one call the way `exhausted = ... ; raise exhausted(...)`
                    # used to.
                    message = (
                        f"provider asked us to wait {delay:.0f}s but only "
                        f"{max(0.0, budget.remaining()):.0f}s of budget remains "
                        f"— {last_error}")
                    if response.status_code == 429:
                        raise RateLimited(message, retry_after=delay)
                    raise BudgetExhausted(message)
                time.sleep(delay)
                continue
            if response.status_code == 429:
                raise RateLimited(last_error,
                                  retry_after=_retry_after_seconds(response, attempt))
            raise ProviderUnavailable(
                f"provider remained unavailable after {_MAX_BACKOFF_TRIES} attempts — "
                f"{last_error}")
        break

    if last_error.startswith(("Connect", "Read", "Write", "Pool", "Network")):
        raise ProviderUnavailable(
            f"provider transport remained unavailable after {_MAX_BACKOFF_TRIES} "
            f"attempts — {last_error}")
    raise RuntimeError(f"Request to {url} failed — {last_error}")


# ── The seam every call site uses ─────────────────────────────────────────────

def make_generator(provider: str, *, system_prompt: str, model: str | None = None,
                   temperature: float | None = None,
                   max_tokens: int = MAX_OUTPUT_TOKENS,
                   budget: "Budget | None" = None):
    """Returns callable(user_message) -> code string.

    temperature=None omits the parameter entirely (required by claude-opus-4-7+,
    which reject it with a 400). Passing a temperature to such a model raises here
    with an actionable message rather than failing at request time.

    This default was a bare 1024 until 2026-07-28 — the last copy of the number
    that produced the truncation confound. It was inert, because every spec floors
    at MAX_OUTPUT_TOKENS and the max() below rescued it, but that is the same
    "the floor will catch it" reasoning that let the anthropic spec run every
    recorded benchmark truncated. The seam's own default should not be a value no
    caller is allowed to pass.

    budget=None keeps the historical unbounded behaviour and is what the bench
    harnesses use — a benchmark run is not racing a subprocess cap and should be
    allowed to wait out a rate limit. The interactive path (generate.py, and so
    the plugin) always passes one. See Budget for why (PF-019).
    """
    spec = get_spec(provider)
    model = resolve_model(provider, model)

    if temperature is not None and not supports_temperature(provider, model):
        raise ValueError(
            f"{model} rejects a `temperature` parameter — pass temperature=None, or "
            f"choose a model that supports it (any free provider does)."
        )

    # See ProviderSpec.min_max_tokens: reasoning models spend this budget on hidden
    # thinking before emitting a single visible token.
    max_tokens = max(max_tokens, spec.min_max_tokens)

    generate = _ADAPTERS[spec.kind](spec, model, system_prompt, temperature, max_tokens,
                                    budget)

    if not spec.strip_fences:
        return generate

    def generate_clean(user_message: str) -> str:
        return strip_code_fences(generate(user_message))

    return generate_clean


# ── Model discovery ───────────────────────────────────────────────────────────

def list_models(provider: str) -> list[str]:
    """Live model ids from the provider. Not a billed generation."""
    spec = get_spec(provider)

    if spec.kind == "openai_compat":
        api_key = os.environ.get(spec.env_var, "") if spec.env_var else "local"
        response = httpx.get(
            f"{spec.base_url}/models",
            headers={"Authorization": f"Bearer {api_key}"},
            timeout=30.0,
        )
        response.raise_for_status()
        return sorted(m["id"] for m in response.json().get("data", []))

    if spec.kind == "gemini":
        from google import genai as gai
        client = gai.Client(api_key=os.environ.get(spec.env_var, ""))
        return sorted(m.name.removeprefix("models/") for m in client.models.list())

    return sorted(m.id for m in anthropic_client().models.list(limit=50).data)


# ── Doctor CLI ────────────────────────────────────────────────────────────────

def _check_one(provider: str) -> dict:
    spec = get_spec(provider)
    report = {
        "provider": provider,
        "free": spec.free,
        "prompt_use": spec.prompt_use,
        "credentials": check_credentials(provider) or "ok",
        "model": resolve_model(provider),
        "models_found": None,
        "status": "",
    }
    if report["credentials"] != "ok":
        report["status"] = "no key"
        return report
    try:
        models = list_models(provider)
        report["models_found"] = len(models)
        default = report["model"]
        report["status"] = "ok" if default in models else f"model {default!r} NOT in live list"
    except Exception as exc:  # noqa: BLE001 — the doctor reports failures, never raises
        report["status"] = f"unreachable: {type(exc).__name__}: {exc}"[:140]
    return report


def _print_reports(reports: list[dict]) -> None:
    header = f"{'PROVIDER':<12} {'FREE':<5} {'KEY':<6} {'PROMPTS':<10} {'MODELS':<7} {'MODEL / STATUS'}"
    print(header)
    print("─" * len(header))
    for r in reports:
        key = "ok" if r["credentials"] == "ok" else "—"
        found = str(r["models_found"]) if r["models_found"] is not None else "—"
        detail = r["model"] if r["status"] == "ok" else r["status"]
        print(f"{r['provider']:<12} {'yes' if r['free'] else 'PAID':<5} "
              f"{key:<6} {r['prompt_use']:<10} {found:<7} {detail}")
    print()
    print("Set PLUGINFORGE_PROVIDER (and optionally PLUGINFORGE_MODEL) in PluginForge/.env.")


def main(argv=None) -> int:
    import argparse
    from dotenv import load_dotenv

    load_dotenv(Path(__file__).parent.parent / ".env")

    parser = argparse.ArgumentParser(description="PluginForge provider doctor.")
    parser.add_argument("--check", metavar="PROVIDER", default="all",
                        help="Provider to check, or 'all' (default: all)")
    parser.add_argument("--list-models", metavar="PROVIDER", default=None,
                        help="Print every live model id for one provider and exit.")
    args = parser.parse_args(argv)

    if args.list_models:
        provider = resolve_provider(args.list_models)
        for model_id in list_models(provider):
            print(model_id)
        return 0

    names = sorted(PROVIDERS) if args.check == "all" else [resolve_provider(args.check)]
    _print_reports([_check_one(n) for n in names])
    return 0


if __name__ == "__main__":
    sys.exit(main())
