#!/usr/bin/env python3
"""
Backward-compatible CLI shim for `universal_lego_bridge.py`.

Consolidated into `brickwright_bridge.py`. All legacy flags (`--debug`,
`--protocol-mode`, `--device-filter`, `--no-auto-reconnect`, `--no-hot-swap`,
`--stats`, `--stats-interval`) are supported directly by `brickwright_bridge.py`.
"""

from __future__ import annotations

import sys
import warnings
from typing import Iterable

import brickwright_bridge


def build_shim_argv(argv: Iterable[str] | None = None) -> list[str]:
    return list(sys.argv[1:] if argv is None else argv)


def main(argv: Iterable[str] | None = None) -> int:
    warnings.warn(
        "universal_lego_bridge.py is deprecated; use brickwright_bridge.py instead.",
        DeprecationWarning,
        stacklevel=2,
    )
    return brickwright_bridge.main(
        build_shim_argv(argv), prog="universal_lego_bridge.py"
    )


if __name__ == "__main__":
    sys.exit(main())
