"""Allow `python3 -m portable_bench` when `benchmarks/` is on PYTHONPATH."""

from __future__ import annotations

from portable_bench.runner import main

if __name__ == "__main__":
    raise SystemExit(main())
