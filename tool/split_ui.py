#!/usr/bin/env python3
# Mechanical extraction of page functions from app_ui.cpp into ui_clock.cpp / ui_bms.cpp.
# Strategy: single translation unit. app_ui.cpp #includes the two page files at EOF,
# and a ui_fwd.h (forward declarations) at top so callers in app_ui.cpp see them.
import re, sys

SRC = "components/ui/app_ui.cpp"
CLOCK = "components/ui/ui_clock.cpp"
BMS = "components/ui/ui_bms.cpp"
FWD = "components/ui/ui_fwd.h"

CLOCK_FUNCS = [
    "rainIntensityColor", "iconForCode", "mediaForCode", "addCloud",
    "rebuildWeatherIcon", "makeFallbackMedia", "loadWeatherMedia",
    "updateHomeWeatherMetrics", "rebuildLauncherIcon", "launcherWrap",
    "createHome", "createRainPage", "showRainPage", "lvglUiShowClock",
]
BMS_FUNCS = [
    "legacyDivider", "addLegacyPageDots", "updateBmsSocBar", "pushBmsPower",
    "drawBmsChart", "createBms", "hasRemainingCapacity", "formatRemainingCapacity",
    "formatChargeEta", "drawCellBattery", "createCells", "lvglUiShowBmsDetail",
    "lvglUiShowCells",
]

def read_lines(path):
    with open(path, "r", encoding="utf-8") as f:
        return f.read().split("\n")

def find_func_span(lines, name):
    # Find first definition of `name` as a function (name followed by '(' at brace depth 0).
    for i, ln in enumerate(lines):
        if re.search(r'\b' + re.escape(name) + r'\s*\(', ln):
            # Must be a definition, not a call: the line should start with a type/static
            # and contain the name as an identifier. Heuristic: previous non-blank line
            # or this line begins a declaration. We accept the first match that is NOT
            # obviously a call inside a statement (i.e., line does not end with ';' before '(').
            stripped = ln.strip()
            # A definition has a return type before the name (e.g. "void foo(");
            # a call site like "foo();" has nothing before the name, so the
            # required return-type capture group would be empty -> rejected.
            m = re.match(r'^(?:static\s+|inline\s+)?([A-Za-z_][\w\s\*&:<>,\.]*?)\b'
                         + re.escape(name) + r'\s*\(', stripped)
            if m and m.group(1).strip() != "":
                # find opening brace from this line forward
                depth = 0
                in_str = False
                in_chr = False
                in_line_comment = False
                brace_line = None
                for j in range(i, len(lines)):
                    s = lines[j]
                    k = 0
                    while k < len(s):
                        c = s[k]
                        if in_line_comment:
                            k += 1
                            continue
                        if c == '/' and k + 1 < len(s) and s[k+1] == '/':
                            in_line_comment = True
                            k += 2
                            continue
                        if in_str:
                            if c == '\\':
                                k += 2
                                continue
                            if c == '"':
                                in_str = False
                            k += 1
                            continue
                        if in_chr:
                            if c == '\\':
                                k += 2
                                continue
                            if c == "'":
                                in_chr = False
                            k += 1
                            continue
                        if c == '"':
                            in_str = True
                            k += 1
                            continue
                        if c == "'":
                            in_chr = True
                            k += 1
                            continue
                        if c == '{':
                            if depth == 0:
                                brace_line = j
                                depth = 1
                                k += 1
                                continue
                            depth += 1
                        el                        if c == '}':
                            depth -= 1
                            if depth == 0:
                                return (i, brace_line, j)  # start, open-brace, end
                        k += 1
                    in_line_comment = False
                raise RuntimeError(f"unbalanced braces for {name}")
    raise RuntimeError(f"function {name} not found")

def capture_signature(lines, start, brace_line):
    # signature = lines[start..brace_line], with trailing '{' replaced by ';'
    sig_lines = lines[start:brace_line+1]
    last = sig_lines[-1]
    # replace the first '{' (and anything after) with ';'
    idx = last.find('{')
    if idx != -1:
        last = last[:idx].rstrip() + ";"
    else:
        last = last.rstrip().rstrip('{').rstrip() + ";"
    sig_lines[-1] = last
    return "\n".join(sig_lines)

def is_static(lines, start):
    return bool(re.match(r'^\s*static\s+', lines[start]))

def main():
    lines = read_lines(SRC)
    spans = {}
    for name in CLOCK_FUNCS + BMS_FUNCS:
        s, brace_line, e = find_func_span(lines, name)
        spans[name] = (s, e)
        print(f"{name}: lines {s+1}-{e+1} (open brace at {brace_line+1})")
    # sort spans by start descending so removal doesn't shift indices
    items = sorted(spans.items(), key=lambda kv: kv[1][0], reverse=True)
    removed = []
    for name, (s, e) in items:
        body = "\n".join(lines[s:e+1])
        removed.append((name, body, is_static(lines, s), capture_signature(lines, s, brace_line)))
        del lines[s:e+1]
    # removed is in reverse order; reverse to original order
    removed.reverse()

    clock_bodies = [b for (n, b, st, sig) in removed if n in CLOCK_FUNCS]
    bms_bodies = [b for (n, b, st, sig) in removed if n in BMS_FUNCS]

    # Build ui_fwd.h: forward declarations of non-static extracted functions
    fwd_decls = []
    clock_static_fwd = []
    bms_static_fwd = []
    for (n, b, st, sig) in removed:
        if st:
            if n in CLOCK_FUNCS:
                clock_static_fwd.append(sig)
            else:
                bms_static_fwd.append(sig)
        else:
            fwd_decls.append(sig)

    fwd_content = "#pragma once\n\n"
    fwd_content += "// Forward declarations for page functions split out of app_ui.cpp.\n"
    fwd_content += "// These live in ui_clock.cpp / ui_bms.cpp (included by app_ui.cpp).\n"
    fwd_content += "\n".join(fwd_decls) + "\n"
    with open(FWD, "w", encoding="utf-8") as f:
        f.write(fwd_content)

    clock_content = "#include \"ui_fwd.h\"\n\n"
    if clock_static_fwd:
        clock_content += "// file-local forward declarations\n"
        clock_content += "\n".join(clock_static_fwd) + "\n\n"
    clock_content += "\n\n".join(clock_bodies) + "\n"
    with open(CLOCK, "w", encoding="utf-8") as f:
        f.write(clock_content)

    bms_content = "#include \"ui_fwd.h\"\n\n"
    if bms_static_fwd:
        bms_content += "// file-local forward declarations\n"
        bms_content += "\n".join(bms_static_fwd) + "\n\n"
    bms_content += "\n\n".join(bms_bodies) + "\n"
    with open(BMS, "w", encoding="utf-8") as f:
        f.write(bms_content)

    # Modify app_ui.cpp: insert #include "ui_fwd.h" after line index 112 (SettingsMenuItem '};'),
    # and append the two page includes at EOF.
    # Find insertion point: first line that is exactly the closing of SettingsMenuItem namespace? use index of struct end.
    # We'll insert after the line containing '};' that closes SettingsMenuItem struct.
    insert_at = None
    for i, ln in enumerate(lines):
        if ln.strip() == "};" and i < 120:
            insert_at = i + 1
            break
    if insert_at is None:
        insert_at = 113
    lines.insert(insert_at, '#include "ui_fwd.h"')
    lines.append("")
    lines.append('// Page implementations split into separate files (single TU).')
    lines.append('#include "ui_clock.cpp"')
    lines.append('#include "ui_bms.cpp"')
    with open(SRC, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))

    print("DONE")
    print(f"clock funcs: {len(clock_bodies)}, bms funcs: {len(bms_bodies)}")
    print(f"app_ui.cpp now {len(lines)} lines")

if __name__ == "__main__":
    main()
