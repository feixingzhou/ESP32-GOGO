"""Compatibility entry point: run corrected-behavior regressions (Linux/WSL).

The 2026-09-07 report documents the original characterization findings.
After their fixes, this entry point must no longer assert that bugs exist.
"""
from pathlib import Path
import runpy

if __name__ == "__main__":
    runpy.run_path(str(Path(__file__).with_name("run_review_regression.py")), run_name="__main__")
