"""16MB production history tests with fake Flash/HTTP (Linux/WSL, ASan/UBSan)."""
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[2]
build = root / "build-16m" / "history-test"
build.mkdir(parents=True, exist_ok=True)
(build / "esp_err.h").write_text("#pragma once\nusing esp_err_t=int;\n")
source = (root / "components/bms_history/bms_history.cpp").read_text(encoding="utf-8")
source = "\n".join(line for line in source.splitlines() if not line.startswith("#include"))
prefix = '#define CONFIG_ESPTOOLPY_FLASHSIZE_16MB 1\n#include "history_fake_sdk.h"\n#include "bms_history.h"\n'
for name in ("history_migration", "history_expand", "history_cells"):
    path = build / (name + ".cpp")
    path.write_text(prefix + source + (root / "tool/tests" / (name + "_test.inc")).read_text(encoding="utf-8"), encoding="utf-8")
    binary = build / name
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
                    "-Wno-unused-variable", "-Wno-unused-function", "-Wno-misleading-indentation",
                    "-fsanitize=address,undefined", "-g", "-pthread",
                    *["-I" + str(root / p) for p in ("tool/tests", "components/app_core/include", "components/bms_history/include")],
                    "-I" + str(build), str(path), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=120)
