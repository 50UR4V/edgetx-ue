#!/usr/bin/env python3
"""Stop edgetx.h from spreading further into headers and hardware code.

Existing includes are listed in check_includes_baseline.txt, which can only
shrink: a new include fails, and so does a baseline entry that has been fixed.
See docs/development/header-guidelines.md.

Usage: check_includes.py [--update]
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "radio" / "src"
BASELINE = Path(__file__).with_name("check_includes_baseline.txt")

INCLUDE = re.compile(r'^\s*#\s*include\s*"(?:\.\./)*edgetx\.h"', re.M)
SRC_EXT = {".c", ".cpp", ".h", ".hpp"}
SKIP_DIRS = {"thirdparty", "tests"}
HARDWARE_DIRS = {"boards", "drivers", "hal", "os", "targets"}


def includers():
    for path in sorted(SRC.rglob("*")):
        rel = path.relative_to(SRC)
        if path.suffix not in SRC_EXT or path.is_dir():
            continue
        if SKIP_DIRS.intersection(rel.parts) or any(p.startswith(".") for p in rel.parts):
            continue
        if INCLUDE.search(path.read_text(errors="replace")):
            yield rel


def restricted(rel):
    # edgetx_core.h is edgetx.h minus the GUI layer, by design
    if rel.as_posix() == "edgetx_core.h":
        return False
    return rel.suffix in {".h", ".hpp"} or rel.parts[0] in HARDWARE_DIRS


CORE_LIST = Path(__file__).with_name("check_includes_core.txt")
CORE_INCLUDE = re.compile(r'^\s*#\s*include\s*"edgetx_core\.h"', re.M)
GUI_INCLUDE = re.compile(
    r'^\s*#\s*include\s*"(?:edgetx|gui|menus|popups|gui_common|draw_functions)\.h"', re.M)


def check_core(update):
    """Files of the firmware core include edgetx_core.h and no GUI header.

    check_includes_core.txt lists them and can only grow: a listed file that
    goes back to edgetx.h fails, and so does a new core file not yet listed.
    """
    core = set()
    bad = 0
    for path in sorted(SRC.rglob("*.cpp")):
        rel = path.relative_to(SRC)
        if SKIP_DIRS.intersection(rel.parts):
            continue
        text = path.read_text(errors="replace")
        if CORE_INCLUDE.search(text):
            core.add(rel.as_posix())
            if GUI_INCLUDE.search(text):
                print(f"{rel}: a core file must not include a GUI header")
                bad = 1
    if update:
        CORE_LIST.write_text("".join(f"{r}\n" for r in sorted(core)))
        print(f"{CORE_LIST.name}: {len(core)} entries")
        return 0
    listed = set(CORE_LIST.read_text().split())
    for rel in sorted(listed - core):
        print(f"{rel}: listed as a core file, must include edgetx_core.h instead of edgetx.h")
        bad = 1
    for rel in sorted(core - listed):
        print(f"{rel}: now a core file, add it to {CORE_LIST.name} (--update)")
        bad = 1
    print(f"core files (edgetx_core.h, no GUI header): {len(core)}")
    return bad


def main():
    found = list(includers())
    current = {r.as_posix() for r in found if restricted(r)}

    if "--update" in sys.argv[1:]:
        BASELINE.write_text("".join(f"{r}\n" for r in sorted(current)))
        print(f"{BASELINE.name}: {len(current)} entries")
        return check_core(True)

    baseline = set(BASELINE.read_text().split())
    new = sorted(current - baseline)
    fixed = sorted(baseline - current)

    for rel in new:
        print(f"{rel}: must not include edgetx.h")
    for rel in fixed:
        print(f"{rel}: no longer includes edgetx.h, remove it from {BASELINE.name}")

    print(f"edgetx.h includes: {len(found)} in total, {len(current)} in headers and hardware code")
    core_bad = check_core(False)
    return 1 if new or fixed or core_bad else 0


if __name__ == "__main__":
    sys.exit(main())
