"""Shared release smoke check types and URL classification."""

from __future__ import annotations

import urllib.parse
from dataclasses import dataclass


@dataclass
class CheckResult:
    name: str
    passed: bool
    detail: str
    skipped: bool = False
    status_label: str | None = None


def is_loopback_url(url: str) -> bool:
    host = (urllib.parse.urlparse(url).hostname or "").lower()
    return host in ("127.0.0.1", "localhost", "::1")
