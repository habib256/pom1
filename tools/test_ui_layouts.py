#!/usr/bin/env python3
"""ui_layouts -- Settings > Layouts, driven in the real window.

Saves the arrangement on screen under a name, closes a window, applies the
saved layout (the window comes back), flips with "Previous layout" twice;
applies ANOTHER machine's arrangement on this one; changes machine through
the command palette and takes its windows back with Previous layout; pins a
layout, which then survives a machine change and a restart on another machine. Asserts on what the windows publish
(src/UiProbe.h) and on the files in ini/layouts. See tools/pom1_ui.py.

Exit codes: 0 pass, 1 fail, 77 skip (no display / no binary).
usage: test_ui_layouts.py <POM1 binary> <work dir>
"""

import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pom1_ui import Checks, NoDisplay, Ui, UiError  # noqa: E402

GLFW_KEY_F9 = 298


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
        s = ui.wait_still("heatmap.btn.Freeze")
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

        # ── The machines' own arrangements are layouts too ──────────────
        # A machine's arrangement says where ITS windows go and how large the
        # main window is; a tool window it never mentions (the heat map) stays
        # as it is — exactly as when the machine itself is changed. So the
        # observable here is the main window's size.
        s = open_layouts(ui)
        c.eq(s["layouts.machines"], "13", "the thirteen machines are listed under yours")
        here = int(s["ui.preset"])
        ours = s["ui.display"]
        other = 3 if here != 3 else 4
        s = ui.press("layouts.machine.%d" % other, settle=30)
        c.ok(s["ui.display"] != ours, "another machine's arrangement, applied here: its main window (%s -> %s)" % (ours, s["ui.display"]))
        c.eq(s["ui.preset"], str(here), "and the MACHINE has not changed")
        open_layouts(ui)
        s = ui.press("layouts.Previous", settle=30)
        c.eq(s["ui.display"], ours, "Previous layout takes it back")

        # ── A machine change brings that machine's windows ──────────────
        def change_machine(query):
            time.sleep(0.4)
            ui.key(GLFW_KEY_F9)                # the command palette
            ui.run(["0:text:" + query], settle=8)
            return ui.run(["0:enter"], settle=40)

        s = change_machine("Bare Apple-1")
        c.eq(s["ui.preset"], "3", "the palette changed the machine")
        c.ok(s["ui.display"] != ours, "the bare Apple-1 comes with its own main window (%s)" % s["ui.display"])
        open_layouts(ui)
        s = ui.press("layouts.Previous", settle=30)
        c.eq(s["ui.display"], ours, "Previous layout: the arrangement of before the machine change")
        c.eq(s["ui.preset"], "3", "on the new machine, which stays")

        # ── Pinned: the same windows whatever the machine ───────────────
        s = open_layouts(ui)
        s = ui.press("layouts.pin.work-bench", settle=10)
        c.eq(s["layouts.pinned"], "work-bench", "pin")
        ui.click(600.0, 700.0)
        s = change_machine("Briel 2003")
        c.eq(s["ui.preset"], "6", "another machine")
        c.eq(s["ui.display"], ours, "pinned: the layout came along instead of that machine's own")
        c.ok(heatmap_shown(s), "with its windows")

    pinned_display = ours
    # ── A second launch, on yet another machine: still pinned ───────────
    with Ui(pom1, work, ["--preset", "4"], fresh=False) as ui:
        s = ui.state(settle=60)
        c.eq(s["ui.preset"], "4", "started on the machine asked for")
        c.ok(heatmap_shown(s), "the pinned layout is applied at start, with no --show")
        # Its size comes back too — unless this session fills the screen: a
        # maximized window keeps its size (the runner's screen is that small).
        print("pinned at %s, started at %s" % (pinned_display, s["ui.display"]))
        s = open_layouts(ui)
        s = ui.press("layouts.pin.work-bench", settle=10)
        c.eq(s["layouts.pinned"], "none", "unpin")
        # ── Forget ──────────────────────────────────────────────────────
        ui.press("layouts.forget.work-bench", settle=10)
        c.ok(not os.path.exists(os.path.join(layouts, "work-bench.pom1layout")), "forget removes the file")
        c.ok(os.path.exists(os.path.join(layouts, "_previous.pom1layout")), "and leaves the previous one")
    # ── What an earlier POM1 left: two files a machine, beside the folder ─
    # They become that machine's layout, lose nothing, and go.
    legacy_ini = ("[Window][Apple 1 Screen]\nPos=10,40\nSize=640,480\nCollapsed=0\n\n"
                  "[Window][Legacy Marker]\nPos=1,2\nSize=3,4\n\n")
    with open(os.path.join(work, "ini", "imgui_preset_05.ini"), "w") as f:
        f.write(legacy_ini)
    with open(os.path.join(work, "ini", "preset_05.size"), "w") as f:
        f.write("1000 600 30 40 0 0\n")
    machine5 = os.path.join(layouts, "_machine-05.pom1layout")
    if os.path.exists(machine5):
        os.remove(machine5)                # as on a machine that never ran this version
    with Ui(pom1, work, ["--preset", "4"], fresh=False) as ui:
        ui.state(settle=30)                # machine 5 is not even the one in use
    c.ok(not os.path.exists(os.path.join(work, "ini", "imgui_preset_05.ini")) and
         not os.path.exists(os.path.join(work, "ini", "preset_05.size")), "the two old files are gone")
    text = open(machine5).read() if os.path.exists(machine5) else ""
    head, _, body = text.partition("\n\n")
    c.eq(body, legacy_ini, "the arrangement is in the machine's layout, byte for byte")
    c.ok("os=1000 600 30 40 0 0" in head.split("\n"), "with the main window's place and size (%r)" % head)
    stray = [n for n in os.listdir(os.path.join(work, "ini")) if n.startswith("imgui_preset_") or n.endswith(".size")]
    c.eq(stray, [], "one folder: nothing of a machine's arrangement is left outside ini/layouts")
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
