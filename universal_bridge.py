#!/usr/bin/env python3
"""
Backward-compatible CLI shim for `universal_bridge.py` (Scratch Link surrogate).

Consolidated into `brickwright_bridge.py`. Invoking this script starts the
unified Brickwright bridge in Scratch Link JSON-RPC 2.0 mode on port 20110
(supporting `--no-ssl`, `--port`, `--debug`, and all unified CLI flags).
"""

from __future__ import annotations

import sys
import warnings
from typing import Iterable

import brickwright_bridge


def build_shim_argv(argv: Iterable[str] | None = None) -> list[str]:
    user_args = list(sys.argv[1:] if argv is None else argv)
    defaults: list[str] = []
    if "--mode" not in user_args:
        defaults.extend(["--mode", "scratchlink"])
    return defaults + user_args


def main(argv: Iterable[str] | None = None) -> int:
    warnings.warn(
        "universal_bridge.py is deprecated; use brickwright_bridge.py --mode scratchlink instead.",
        DeprecationWarning,
        stacklevel=2,
    )
    return brickwright_bridge.main(build_shim_argv(argv), prog="universal_bridge.py")


if __name__ == "__main__":
    sys.exit(main())
