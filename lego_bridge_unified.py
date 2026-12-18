#!/usr/bin/env python3
"""
Backward-compatible CLI shim for `lego_bridge_unified.py`.

Consolidated into `brickwright_bridge.py`. Invoking this script starts the
unified Brickwright bridge in legacy multi-port mode for NXT (8080),
SPIKE (8081), Boost (8082), and EV3 (8083), while forwarding all CLI flags.
"""

from __future__ import annotations

import sys
import warnings
from typing import Iterable

import brickwright_bridge


def build_shim_argv(argv: Iterable[str] | None = None) -> list[str]:
    user_args = list(sys.argv[1:] if argv is None else argv)
    defaults: list[str] = []
    if "--port" not in user_args and "--multi-port" not in user_args:
        defaults.append("--multi-port")
    if "--hubs" not in user_args and "--device-filter" not in user_args:
        defaults.extend(["--hubs", "nxt", "spike", "boost", "ev3"])
    return defaults + user_args


def main(argv: Iterable[str] | None = None) -> int:
    warnings.warn(
        "lego_bridge_unified.py is deprecated; use brickwright_bridge.py instead.",
        DeprecationWarning,
        stacklevel=2,
    )
    return brickwright_bridge.main(build_shim_argv(argv), prog="lego_bridge_unified.py")


if __name__ == "__main__":
    sys.exit(main())
