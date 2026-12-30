"""What is wrong with this computer's setup, and the one thing to do about it.

A missing compiler, a refused key or a full disk used to reach the user as "LLM error", and
the first cost three model calls: "no such file: faust" went back to the model as if its
patch had failed to compile.
"""
from __future__ import annotations

import errno
import os
import re
import shutil
import socket
import subprocess
import tempfile
from pathlib import Path

import providers

ENV_FILE = Path(__file__).resolve().parent.parent / ".env"
NO_FAUST = "Faust is not installed. Install the package named faust, then try again."
BAD_FAUST = "Faust is installed but does not start. Install the package named faust again, then try again."
DISK_FULL = "The disk is full. Free some space, then try again."
NO_PACKAGES = "Python is missing packages that generation needs. Run install.sh again."
SPACE = 1 << 20   # more than a patch and its C++ need


class SetupProblem(RuntimeError):
    """Nothing the model writes can help. The text is what to do."""


def check() -> None:
    """Raises SetupProblem. Runs before the first model call, so that none is wasted."""
    if shutil.which("faust") is None:
        raise SetupProblem(NO_FAUST)
    try:
        if subprocess.run(["faust", "--version"], capture_output=True, timeout=10).returncode != 0:
            raise SetupProblem(BAD_FAUST)   # its libraries moved in an upgrade, say
    except subprocess.TimeoutExpired:
        pass   # a very busy computer: not proof of anything
    except OSError as exc:
        raise SetupProblem(BAD_FAUST) from exc
    try:
        # Buffered, because an unbuffered write to a nearly full disk writes what fits and
        # raises nothing.
        with tempfile.TemporaryFile() as probe:
            probe.write(bytes(SPACE))
    except OSError as exc:
        # With no room at all, Python only says that no folder is usable.
        full = is_disk_full(exc) or any(map(_no_room, ("/tmp", os.environ.get("TMPDIR"))))
        raise SetupProblem(DISK_FULL if full else
                           f"Can't write to the temporary folder ({exc.strerror}).") from exc


def _no_room(folder: str | None) -> bool:
    try:
        return bool(folder) and shutil.disk_usage(folder).free < SPACE
    except OSError:
        return False


def is_disk_full(exc: BaseException) -> bool:
    return isinstance(exc, OSError) and exc.errno in (errno.ENOSPC, errno.EDQUOT)


def _is_offline(exc: BaseException | None) -> bool:
    """No connection at all, in the words of our own REST code or of either SDK."""
    seen = 0
    while exc is not None and seen < 10:   # the SDKs wrap the real error
        if (isinstance(exc, (ConnectionError, socket.gaierror))
                or type(exc).__name__ in ("APIConnectionError", "ConnectError")
                or isinstance(exc, providers.ProviderUnavailable) and "transport" in str(exc)):
            return True
        exc, seen = exc.__cause__ or exc.__context__, seen + 1
    return False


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
    if isinstance(exc, ImportError):
        return NO_PACKAGES
    spec = providers.get_spec(provider) if provider else None
    # The REST providers say "HTTP 401", Anthropic has a status_code, and Google says "API key
    # not valid", "expired" or "was reported as leaked" under a 400 or a 403.
    if (getattr(exc, "status_code", None) == 401
            or re.search(r"HTTP 401\b|API key (not valid|expired|was reported)|API_KEY_INVALID", str(exc))):
        key = spec.env_var if spec and spec.env_var else "The API key"
        return f"{key} was refused. Check it in {ENV_FILE}, then try again."
    if _is_offline(exc):
        if spec is None:
            return "Can't reach the model. Check your internet connection, then try again."
        return ("Ollama isn't answering. Start it, then try again." if provider == "ollama"
                else f"Can't reach {provider}. Check your internet connection, then try again.")
    return None
