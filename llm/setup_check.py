"""What is wrong with this computer's setup, and the one thing to do about it.

A missing compiler, a refused key or a full disk used to reach the user as "LLM error", and
the first cost three model calls: "no such file: faust" went back to the model as if its
patch had failed to compile.
"""
from __future__ import annotations

import errno
import re
import shutil
import tempfile
from pathlib import Path

import providers

ENV_FILE = Path(__file__).resolve().parent.parent / ".env"
NO_FAUST = "Faust is not installed. Install the package named faust, then try again."
DISK_FULL = "The disk is full. Free some space, then try again."


class SetupProblem(RuntimeError):
    """Nothing the model writes can help. The text is what to do."""


def check() -> None:
    """Raises SetupProblem. Runs before the first model call, so that none is wasted."""
    if shutil.which("faust") is None:
        raise SetupProblem(NO_FAUST)
    try:
        with tempfile.TemporaryFile(buffering=0) as probe:
            probe.write(bytes(1 << 20))   # more than a patch and its C++ need
    except OSError as exc:
        raise SetupProblem(DISK_FULL if is_disk_full(exc) else
                           f"Can't write to the temporary folder ({exc.strerror}).") from exc


def is_disk_full(exc: BaseException) -> bool:
    return isinstance(exc, OSError) and exc.errno in (errno.ENOSPC, errno.EDQUOT)


def missing_key(provider: str) -> str:
    return f"Add {providers.get_spec(provider).env_var} to {ENV_FILE}, then try again."


def what_to_do(exc: BaseException, provider: str | None) -> str | None:
    """One action for the status line, or None if this isn't about the setup.

    `provider` is None when it isn't certain which one failed (a second version).
    """
    if isinstance(exc, SetupProblem):
        return str(exc)
    if is_disk_full(exc):
        return DISK_FULL
    spec = providers.get_spec(provider) if provider else None
    # The REST providers say "HTTP 401", Google "API key not valid" under a 400.
    if re.search(r"HTTP 401\b|API key not valid|API_KEY_INVALID", str(exc)):
        key = spec.env_var if spec and spec.env_var else "The API key"
        return f"{key} was refused. Check it in {ENV_FILE}, then try again."
    if isinstance(exc, providers.ProviderUnavailable) and "transport" in str(exc):
        if spec is None:
            return "Can't reach the model. Check your internet connection, then try again."
        return ("Ollama isn't answering. Start it, then try again." if provider == "ollama"
                else f"Can't reach {provider}. Check your internet connection, then try again.")
    return None
