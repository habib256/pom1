#!/usr/bin/env python3
"""ui_layouts -- Settings > Layouts, driven in the real window.

Saves the arrangement on screen under a name, closes a window, applies the
saved layout (the window comes back), then flips with "Previous layout" twice;
finally a Reset can be taken back. Asserts on what the windows publish
(src/UiProbe.h) and on the files in ini/layouts. See tools/pom1_ui.py.

Exit codes: 0 pass, 1 fail, 77 skip (no display / no binary).
usage: test_ui_layouts.py <POM1 binary> <work dir>
"""

import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pom1_ui import Checks, NoDisplay, Ui, UiError  # noqa: E402


def open_layouts(ui):
    """Open Settings > Layouts. The menu bar says nothing about itself, so the
    Settings title is found by trying along the bar until its Layouts entry
    shows up; then the submenu is opened."""
    time.sleep(0.35)                      # not a double-click with whatever came before
    for x in range(40, 400, 18):
        s = ui.click(float(x), 10.0)
        if s.get("layouts.menuDrawn") == s["ui.frame"]:      # Settings is open in the frame just dumped
            return ui.press("layouts.menu")
        time.sleep(0.35)
    raise UiError("Settings > Layouts was not found along the menu bar")


def heatmap_shown(s):
    return int(s["ui.frame"]) - int(s["heatmap.drawn"]) <= 1


def run(pom1, work):
    c = Checks()
    work = os.path.abspath(work)
    layouts = os.path.join(work, "ini", "layouts")
    with Ui(pom1, work, ["--show", "MemoryHeatmap"]) as ui:
        s = ui.state(settle=40)
        c.ok(heatmap_shown(s), "the heat map is open to begin with")

        # ── Save the arrangement on screen ──────────────────────────────
        s = open_layouts(ui)
        c.eq(s["layouts.count"], "0", "no personal layout yet")
        ui.press("layouts.name")
        ui.type("Work Bench")
        c.ok(os.path.exists(os.path.join(layouts, "work-bench.pom1layout")), "Save current writes ini/layouts/work-bench.pom1layout")
        s = open_layouts(ui)
        c.eq(s["layouts.count"], "1", "and the menu lists it")
        ui.click(600.0, 700.0)            # close the menus

        # ── Close a window, bring the arrangement back ──────────────────
        time.sleep(0.4)
        s = ui.state()
        wx, wy = (float(v) for v in s["heatmap.window"].split(","))
        ww, _ = (float(v) for v in s["heatmap.windowSize"].split(","))
        s = ui.click(wx + ww - 11.0, wy + 11.0, settle=12)
        c.ok(not heatmap_shown(s), "the heat map is closed")
        open_layouts(ui)
        s = ui.press("layouts.apply.work-bench", settle=20)
        c.ok(heatmap_shown(s), "applying the saved layout opens it again")
        c.ok(os.path.exists(os.path.join(layouts, "_previous.pom1layout")), "and keeps what was on screen as the previous one")

        # ── Previous layout flips between the two ───────────────────────
        open_layouts(ui)
        s = ui.press("layouts.Previous", settle=20)
        c.ok(not heatmap_shown(s), "Previous layout: the arrangement without the heat map")
        open_layouts(ui)
        s = ui.press("layouts.Previous", settle=20)
        c.ok(heatmap_shown(s), "Previous layout again: back to the one with it")

        # ── Forget ──────────────────────────────────────────────────────
        open_layouts(ui)
        ui.press("layouts.forget.work-bench", settle=10)
        c.ok(not os.path.exists(os.path.join(layouts, "work-bench.pom1layout")), "forget removes the file")
        c.ok(os.path.exists(os.path.join(layouts, "_previous.pom1layout")), "and leaves the previous one")
    return c.done("ui_layouts")


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    pom1, work = sys.argv[1], sys.argv[2]
    if not os.path.exists(pom1):
        print("SKIP: no POM1 binary at " + pom1)
        return 77
    try:
        return run(pom1, work)
    except NoDisplay as error:
        print("SKIP: the POM1 window did not come up (no display?)\n" + str(error))
        return 77
    except UiError as error:
        print("FAIL: " + str(error))
        return 1


if __name__ == "__main__":
    sys.exit(main())
