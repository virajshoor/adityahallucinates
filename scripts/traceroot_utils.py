"""Optional TraceRoot instrumentation helpers.

The benchmark scripts remain dependency-free unless tracing is explicitly enabled.
Install the modern SDK with Python 3.11+ and set TRACEROOT_API_KEY to export spans.
"""
from __future__ import annotations

import os
import re
import subprocess
from functools import wraps
from typing import Any, Callable, TypeVar

F = TypeVar("F", bound=Callable[..., Any])

try:  # TraceRoot 0.5+ exposes initialize/observe; older unrelated 0.0.x builds do not.
    import traceroot as _traceroot

    if not hasattr(_traceroot, "initialize") or not hasattr(_traceroot, "observe"):
        raise ImportError("traceroot SDK is too old")
except Exception:  # pragma: no cover - intentionally optional
    _traceroot = None


def _git_output(*args: str) -> str:
    try:
        return subprocess.check_output(
            ["git", "-C", os.path.dirname(os.path.dirname(os.path.abspath(__file__))), *args],
            stderr=subprocess.DEVNULL,
            text=True,
        ).strip()
    except Exception:
        return ""


def _git_repo() -> str:
    url = _git_output("config", "--get", "remote.origin.url")
    match = re.search(r"github\.com[:/]([^/]+/[^/.]+)(?:\.git)?$", url)
    return match.group(1) if match else "virajshoor/adityahallucinates"


def _configured() -> bool:
    if _traceroot is None:
        return False
    if os.getenv("TRACEROOT_ENABLED", "1").lower() in {"0", "false", "no"}:
        return False
    return bool(os.getenv("TRACEROOT_API_KEY"))


def init_traceroot() -> bool:
    """Initialize TraceRoot when explicitly configured; otherwise become a no-op."""
    if not _configured():
        return False
    _traceroot.initialize(
        git_repo=os.getenv("TRACEROOT_GIT_REPO") or _git_repo(),
        git_ref=os.getenv("TRACEROOT_GIT_REF") or _git_output("rev-parse", "HEAD") or None,
    )
    return True


def observe(**observe_kwargs: Any) -> Callable[[F], F]:
    """Use traceroot.observe when available, otherwise an identity decorator."""
    if _configured():
        return _traceroot.observe(**observe_kwargs)

    def decorator(func: F) -> F:
        @wraps(func)
        def wrapper(*args: Any, **kwargs: Any) -> Any:
            return func(*args, **kwargs)

        return wrapper  # type: ignore[return-value]

    return decorator


def update_current_span(**kwargs: Any) -> None:
    if _configured() and hasattr(_traceroot, "update_current_span"):
        _traceroot.update_current_span(**kwargs)


def shutdown_traceroot() -> None:
    if not _configured():
        return
    if hasattr(_traceroot, "flush"):
        _traceroot.flush()
    if hasattr(_traceroot, "shutdown"):
        _traceroot.shutdown()
