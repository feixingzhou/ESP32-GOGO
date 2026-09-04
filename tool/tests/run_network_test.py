"""Run the production network implementation against a deterministic host driver.

Linux/WSL: python3 tool/tests/run_network_test.py
Only SDK include directives are substituted; no function bodies are rewritten.
"""
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[2]
build = root / "build-16m" / "network-test"
build.mkdir(parents=True, exist_ok=True)
header = (root / "components/network/include/network.h").read_text(encoding="utf-8")
source = (root / "components/network/network.cpp").read_text(encoding="utf-8")
production = "\n".join(line for line in (header + "\n" + source).splitlines()
                       if not line.startswith(("#include", "#pragma once")))
(build / "network_under_test.inc").write_text(production, encoding="utf-8")
executable = build / "network_startup_test"
subprocess.run([
    "g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
    "-Wno-unused-variable", "-pthread", "-fsanitize=address,undefined", "-g",
    "-I" + str(root / "components/app_core/include"), "-I" + str(build),
    str(root / "tool/tests/network_startup_test.cpp"), "-o", str(executable),
], check=True)
subprocess.run([str(executable)], check=True, timeout=20)
