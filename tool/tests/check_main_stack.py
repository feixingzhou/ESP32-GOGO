"""Compile with the selected IDF flags and check main-task stack budgets.

Run after exporting ESP-IDF: python tool/tests/check_main_stack.py
The 2 KiB reserve covers unmeasured SDK/driver/logging frames; this static
budget check supplements, and does not replace, hardware stack-watermark tests.
"""
import argparse
import json
import os
from pathlib import Path
import re
import shlex
import subprocess

root = Path(__file__).resolve().parents[2]
parser = argparse.ArgumentParser()
parser.add_argument("--build-dir", default="build-16m")
args = parser.parse_args()
build = root / args.build_dir
out = build / "stack-budget"
out.mkdir(exist_ok=True)
for item in json.loads((build / "compile_commands.json").read_text()):
    name = Path(item["file"]).name
    if name not in ("main.cpp", "app_storage.cpp"):
        continue
    command = re.sub(r' -o ("[^"]*"|\S+)',
                     ' -o "' + (out / (name + ".obj")).as_posix() + '"', item["command"])
    command += " -fstack-usage"
    subprocess.run(command if os.name == "nt" else shlex.split(command),
                   cwd=item["directory"], check=True)

names = ("void app_main()", "modify_selected_setting()", "button_bms_module(",
         "persist_runtime_state()", "persist_last_wifi_profile(",
         "app_storage_apply_patch(", "save_settings_unlocked(")
sizes = {}
for path in out.glob("*.su"):
    for line in path.read_text().splitlines():
        function, size, kind = line.rsplit("\t", 2)
        for name in names:
            if name not in function or (name == names[0] and not function.endswith(name)):
                continue
            assert kind == "static", (name, kind)
            sizes[name] = max(sizes.get(name, 0), int(size))
assert set(sizes) == set(names), ("missing stack reports", sizes)
assert sizes[names[0]] <= 1024, ("app_main permanent frame grew", sizes[names[0]])
base = sizes[names[0]] + sizes["app_storage_apply_patch("] + sizes["save_settings_unlocked("]
for name in names[1:5]:
    total = base + sizes[name]
    assert total <= 6144, (name, "leaves less than 2 KiB for SDK calls", total)
    print(f"{name}: measured caller/save chain {total} bytes, budget 6144 / task 8192")
print(f"app_main permanent frame: {sizes[names[0]]} bytes (budget 1024)")
(out / "sizes.json").write_text(json.dumps(sizes, indent=2))
