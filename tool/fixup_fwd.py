#!/usr/bin/env python3
# Fixup: regenerate ui_fwd.h with proper forward declarations (was corrupted
# with full function bodies), and fix the broken static fwd-decl line in
# ui_clock.cpp. The extracted function bodies in ui_clock.cpp / ui_bms.cpp
# and the stripped app_ui.cpp are already correct.
import re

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

def read(p):
    with open(p, "r", encoding="utf-8") as f:
        return f.read()

def find_signature(text, name):
    # Match the single-line definition opening:  ret name(...) {
    # Signatures are single-line with no nested parentheses, so forbid
    # newlines and '(' inside the parameter list to avoid over-matching
    # into the function body.
    pat = re.compile(r'^(?:static\s+|inline\s+)?[A-Za-z_][\w\s\*&:<>,\.]*?\b'
                     + re.escape(name) + r'\s*\([^()\n]*\)\s*\{\s*$', re.M)
    m = pat.search(text)
    if not m:
        raise RuntimeError(f"cannot find definition of {name}")
    line = m.group(0)
    # convert trailing ' {' into ';'
    decl = re.sub(r'\s*\{\s*$', ';', line)
    return decl, m.group(0).lstrip().startswith('static')

def main():
    clock_text = read(CLOCK)
    bms_text = read(BMS)

    fwd = ["#pragma once", "",
           "// Forward declarations for page functions split out of app_ui.cpp.",
           "// These live in ui_clock.cpp / ui_bms.cpp (included by app_ui.cpp).", ""]
    static_fix = None  # (name, correct decl)
    for name in CLOCK_FUNCS + BMS_FUNCS:
        txt = clock_text if name in CLOCK_FUNCS else bms_text
        decl, is_static = find_signature(txt, name)
        if is_static:
            # static functions are file-local; declare only in their own file
            if name in CLOCK_FUNCS:
                static_fix = (name, decl)
            # (no bms static functions)
        else:
            fwd.append(decl)
    with open(FWD, "w", encoding="utf-8") as f:
        f.write("\n".join(fwd) + "\n")
    print("ui_fwd.h regenerated with", len(fwd) - 5, "declarations")

    # NOTE: the static forward-declaration in ui_clock.cpp is already correct
    # (a ';' declaration). Re-running the in-file replacement here would also
    # match the real definition (which ends in '{') and corrupt it, so we skip
    # the in-file edit on regeneration.

if __name__ == "__main__":
    main()
