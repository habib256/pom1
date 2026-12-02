#!/usr/bin/env python3
"""ui_heatmap -- the Memory Heatmap, driven like a user and checked like a test.

Starts the POM1 GUI on a BASIC loop with Windows > Tools > Memory Heatmap open,
performs every gesture the window offers through `--ui-script`
(tools/pom1_ui.py) and asserts on the state the window publishes
(src/UiProbe.h) and on the files it writes. Nothing here looks at pixels:
where a click goes is read from the window, and what it did is read back.

Covered: the toolbar (Freeze, Recent / Count, the chips, Fit, Clear, View,
Hottest, Go to, PNG), select / let go, wheel zoom about the pointer, drag to
pan, shift-drag for a range and its menu (watchpoints on every byte, zoom,
forget), a byte's menu (watch, breakpoint, watchpoint, listing), double-click,
the magnified pages, the minimap, Home, the saved options across two
launches, the recording stopping when the window is collapsed — and
File > Save Screenshot (F12).

Exit codes: 0 pass, 1 fail, 77 skip (no display / no binary).
usage: test_ui_heatmap.py <POM1 binary> <work dir>
"""

import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pom1_ui import Checks, NoDisplay, Ui, UiError  # noqa: E402

GLFW_KEY_F12 = 301
BASIC = "E000R\n10 A=A+1\n20 IF A>1000 THEN A=0\n30 GOTO 10\nRUN\n"


def png_size(path):
    with open(path, "rb") as f:
        head = f.read(24)
    if head[:8] != b"\x89PNG\r\n\x1a\n":
        return None
    return struct.unpack(">II", head[16:24])


class Map:
    """The map's geometry, from the state: where a byte is and what is where."""

    def __init__(self, state):
        self.x0, self.y0, self.x1, self.y1 = (float(v) for v in state["heatmap.map"].split(","))
        self.scale, self.sx, self.sy, self.px, self.py = (float(v) for v in state["heatmap.view"].split(","))

    def address_at(self, x, y):
        cx, cy = (x - self.x0) / self.sx + self.px, (y - self.y0) / self.sy + self.py
        return ((255 - int(cy)) << 8) | int(cx)

    def point_of(self, address):
        cx, cy = (address & 0xFF) + 0.5, (255 - (address >> 8)) + 0.5
        return (self.x0 + (cx - self.px) * self.sx, self.y0 + (cy - self.py) * self.sy)

    def centre(self):
        return ((self.x0 + self.x1) / 2.0, (self.y0 + self.y1) / 2.0)

    def shows(self, address):
        x, y = self.point_of(address)
        return self.x0 <= x <= self.x1 and self.y0 <= y <= self.y1


def front(ui):
    """Another window has opened over the map (the listing): close it, as a
    user who wants the map back does."""
    time.sleep(0.4)
    s = ui.state()
    if int(s["ui.frame"]) - int(s.get("listing.drawn", "-99")) <= 1:
        x0, y0, x1, _ = (float(v) for v in s["listing.window"].split(","))
        ui.click(x1 - 11.0, y0 + 11.0, settle=10)
    time.sleep(0.4)


def hexaddr(a):
    return "%04X" % a


def run(pom1, work):
    c = Checks()
    work = os.path.abspath(work)
    paste = os.path.join(os.path.dirname(work), os.path.basename(work) + "_basic.txt")
    os.makedirs(os.path.dirname(work), exist_ok=True)      # a fresh build tree has no work directory yet
    with open(paste, "w") as f:
        f.write(BASIC)
    args = ["--show", "MemoryHeatmap", "--paste", paste]

    with Ui(pom1, work, args) as ui:
        # ── The recording is live ───────────────────────────────────────
        # BASIC is typed in through the keyboard: wait for it in REAL time (a
        # frame count says nothing — frames come faster with no vsync).
        deadline = time.time() + 20.0
        while True:
            s = ui.state(settle=10)
            touched = dict(kv.split(":") for kv in s["heatmap.touched"].split())
            if (int(touched["exec"]) > 200 and int(touched["write"]) > 5) or time.time() > deadline:
                break
            time.sleep(0.2)
        s = ui.wait_still("heatmap.btn.Freeze")     # the window has finished arriving
        c.eq(s.get("heatmap.recording"), "1", "the recording runs while the window is drawn")
        c.ok(int(touched["exec"]) > 200, "BASIC executes hundreds of bytes (%s)" % s["heatmap.touched"])
        c.ok(int(touched["write"]) > 5 and int(touched["read"]) > 20, "and reads and writes (%s)" % s["heatmap.touched"])
        c.eq(s["heatmap.atFit"], "1", "the window opens on the whole map")
        c.eq(s["heatmap.selected"], "none", "nothing selected at first")
        c.ok(s["heatmap.pages"] != "none", "the three pages are shown (%s)" % s["heatmap.pages"])

        # ── Toolbar ────────────────────────────────────────────────────
        def frozen(value):
            return lambda st: st["heatmap.frozen"] == value

        def option(word):
            return lambda st: word in st["heatmap.options"]

        c.eq(ui.press("heatmap.btn.Freeze", until=frozen("1"))["heatmap.frozen"], "1", "Freeze")
        c.eq(ui.press("heatmap.btn.Freeze", until=frozen("0"))["heatmap.frozen"], "0", "Freeze again lets go")
        c.ok("mode=count" in ui.press("heatmap.btn.Count", until=option("mode=count"))["heatmap.options"], "Count")
        c.ok("mode=recent" in ui.press("heatmap.btn.Recent", until=option("mode=recent"))["heatmap.options"], "Recent")
        for chip, word in (("Write", "write"), ("Read", "read"), ("Exec", "exec")):
            off, on = word + "=0", word + "=1"
            c.ok(off in ui.press("heatmap.btn." + chip, until=option(off))["heatmap.options"], "the %s chip hides its kind" % chip)
            c.ok(on in ui.press("heatmap.btn." + chip, until=option(on))["heatmap.options"], "and shows it again")

        # ── Select, let go ─────────────────────────────────────────────
        m = Map(ui.state())
        x, y = float(int(m.x0 + 200)), float(int(m.y0 + 50))    # the pointer sits on whole points
        want = m.address_at(x, y)
        c.eq(ui.click(x, y)["heatmap.selected"], hexaddr(want), "a click selects the byte under it")
        time.sleep(0.6)                    # sooner, the second click makes a double-click
        c.eq(ui.click(x, y)["heatmap.selected"], "none", "a second click lets go")

        # ── Go to, the minimap, Home, Fit ──────────────────────────────
        ui.press("heatmap.btn.addr")
        s = ui.type("0024")
        c.eq(s["heatmap.selected"], "0024", "Go to selects the address typed")
        c.eq(s["heatmap.atFit"], "0", "and zooms in")
        m = Map(s)
        c.ok(m.shows(0x0024), "the byte is in view")
        c.ok(m.sx >= 12.0 and abs(m.sx - m.sy) < 0.01, "zoomed to square cells one can read (%.1f)" % m.sx)
        c.ok(s["heatmap.mini"] != "none", "zoomed in, the minimap shows")
        mini = ui.rect("heatmap.mini", s)
        # The inset moved out of the selected byte's way: it does not cover it.
        bx, by = m.point_of(0x0024)
        c.ok(not (mini[0] <= bx <= mini[2] and mini[1] <= by <= mini[3]), "the minimap does not hide the selection")
        s = ui.click((mini[0] + mini[2]) / 2.0, (mini[1] + mini[3]) / 2.0)
        m = Map(s)
        cx, cy = m.centre()
        c.near((cx - m.x0) / m.sx + m.px, 128.0, 1.5, "a click in the middle of the minimap centres the view (x)")
        c.near((cy - m.y0) / m.sy + m.py, 128.0, 1.5, "and (y)")
        c.eq(s["heatmap.selected"], "0024", "without touching the selection")
        c.eq(ui.run(["0:home"])["heatmap.atFit"], "1", "Home shows the whole map")
        ui.press("heatmap.btn.addr")
        c.eq(ui.type("FF00")["heatmap.atFit"], "0", "Go to again")
        s = ui.press("heatmap.btn.Fit")
        c.eq(s["heatmap.atFit"], "1", "Fit")
        c.eq(s["heatmap.mini"], "none", "at the fit the map is its own overview")

        # ── Wheel: zoom about the pointer ──────────────────────────────
        m = Map(s)
        # At the fit a row is under a point tall and the pointer sits on WHOLE
        # points (as a real one does): aim at a whole point, ask what is there.
        x, y = float(int(m.x0 + 120)), float(int(m.y0 + 160))
        under = m.address_at(x, y)
        s = ui.wheel(x, y, 9)
        z = Map(s)
        c.ok(z.scale > m.scale * 5.0, "nine notches zoom in (%.2f -> %.2f)" % (m.scale, z.scale))
        c.eq(s["heatmap.hover"], hexaddr(under), "the byte under the pointer stays under it")
        # ── Drag: pan ──────────────────────────────────────────────────
        s = ui.drag(x, y, x + 60, y - 30)
        p = Map(s)
        c.near(p.px, max(0.0, z.px - 60 / z.sx), 0.6, "a drag pans by what the pointer moved (x)")
        c.near(p.py, z.py + 30 / z.sy, 0.6, "and (y)")
        c.eq(s["heatmap.range"], "none", "a plain drag selects nothing")

        # ── Shift-drag: a range, in address order ──────────────────────
        # Let go of any selection first — one click on the selected byte, and
        # no second one on its heels (that would be a double-click: the listing
        # opens, over the map).
        time.sleep(0.4)
        if s["heatmap.selected"] != "none":
            ui.click(*p.point_of(int(s["heatmap.selected"], 16)))
            time.sleep(0.4)
        a = p.address_at(p.x0 + 300.2, p.y0 + 100.3)
        b = a - 5                                          # leftwards: the range is still lo-hi
        (ax, ay), (bx, by) = p.point_of(a), p.point_of(b)
        s = ui.drag(ax, ay, bx, by, shift=True)
        c.eq(s["heatmap.range"], "%s-%s" % (hexaddr(min(a, b)), hexaddr(max(a, b))), "shift-drag takes the bytes between its ends")
        size = abs(a - b) + 1
        c.ok(1 < size <= 256, "a range small enough for watchpoints (%d bytes)" % size)
        mid = ((ax + bx) / 2.0, ay)
        s = ui.right_click(*mid)
        c.eq(s["heatmap.menu"], "range", "a right click inside it opens the range's menu")
        s = ui.press("heatmap.menu.StopWritten")
        c.eq(s["debug.watchpoints"], str(size), "Stop when written: a watchpoint a byte")
        c.eq(s["heatmap.menu"], "none", "the menu closed")
        ui.right_click(*mid)
        c.eq(ui.press("heatmap.menu.ClearWatch")["debug.watchpoints"], "0", "Clear its watchpoints")
        ui.right_click(*mid)
        s = ui.press("heatmap.menu.Zoom")
        zr = Map(s)
        c.ok(zr.shows(min(a, b)) and zr.shows(max(a, b)), "Zoom on the range shows both its ends")
        c.ok(zr.scale > p.scale, "larger than before")
        ui.right_click(*zr.point_of(min(a, b)))
        c.eq(ui.press("heatmap.menu.Forget")["heatmap.range"], "none", "Forget the range")

        # ── A byte's menu ──────────────────────────────────────────────
        target = min(a, b) + 1
        s = ui.right_click(*zr.point_of(target))
        c.eq(s["heatmap.menu"], "byte", "outside a range, the byte's menu")
        c.eq(ui.press("heatmap.menu.Watch")["watch.count"], "1", "Add to Watch")
        ui.right_click(*zr.point_of(target))
        c.eq(ui.press("heatmap.menu.Breakpoint")["debug.breakpoints"], "1", "Breakpoint here")
        ui.right_click(*zr.point_of(target))
        c.eq(ui.press("heatmap.menu.StopRead")["debug.watchpoints"], "1", "Stop when read")
        ui.right_click(*zr.point_of(target))
        s = ui.press("heatmap.menu.Disassembly")
        c.eq(s["listing.anchor"], hexaddr(target), "Show in Disassembly sends the listing there")
        c.eq(s["listing.followPc"], "0", "and stops it following the PC")
        front(ui)                          # the listing just opened, over the map
        ui.right_click(*zr.point_of(target + 3))
        s = ui.press("heatmap.menu.ShowOnMap")
        c.eq(s["heatmap.selected"], hexaddr(target + 3), "Show on the map selects it")

        # ── Double-click: the listing ──────────────────────────────────
        m = Map(s)
        other = target + 5 if m.shows(target + 5) else target
        s = ui.double_click(*m.point_of(other))
        c.eq(s["listing.anchor"], hexaddr(other), "a double-click opens the listing on the byte")
        c.eq(s["heatmap.selected"], hexaddr(other), "and leaves it selected")
        front(ui)

        # ── The magnified pages: the same bytes ────────────────────────
        s = ui.press("heatmap.btn.Fit")
        page = ui.rect("heatmap.page.0", s)
        cell = (page[2] - page[0]) / 16.0
        s = ui.click(page[0] + 4.5 * cell, page[1] + 2.5 * cell)
        c.eq(s["heatmap.selected"], "0024", "a click in the zero page grid selects $0024")
        page = ui.rect("heatmap.page.1", s)
        s = ui.click(page[0] + 15.5 * cell, page[1] + 15.5 * cell)
        c.eq(s["heatmap.selected"], "01FF", "the stack grid's last cell is $01FF")
        page = ui.rect("heatmap.page.2", s)
        s = ui.right_click(page[0] + 2.5 * cell, page[1] + 1.5 * cell)
        c.eq(s["heatmap.menu"], "byte", "a right click in the I/O grid opens the byte's menu")
        c.eq(ui.press("heatmap.menu.ShowOnMap")["heatmap.selected"], "D012", "on $D012")

        # ── Hottest, Clear ─────────────────────────────────────────────
        s = ui.press("heatmap.btn.Hottest")
        c.ok(int(s.get("heatmap.hot.count", "0")) > 0, "Hottest lists bytes")
        s = ui.press("heatmap.hot.first")
        if s["heatmap.selected"] == "D012":    # the list was taken again under the click: once more
            print("Hottest: first click did not choose (%s rows); again" % s.get("heatmap.hot.count"))
            time.sleep(0.7)
            if "heatmap.hot.first" not in ui.state():
                ui.press("heatmap.btn.Hottest")
            s = ui.press("heatmap.hot.first")
        hot = s["heatmap.selected"]
        c.ok(hot not in ("none", "D012"), "choosing the hottest selects it (%s)" % hot)
        counts = dict(kv.split(":") for kv in s["heatmap.selected.counts"].split())
        most = max(int(v) for v in counts.values())
        c.ok(most > 200, "it was touched hundreds of times at least (%s)" % s["heatmap.selected.counts"])
        s = ui.press("heatmap.btn.Clear", settle=3)
        counts = dict(kv.split(":") for kv in s["heatmap.selected.counts"].split())
        # The program keeps running: what matters is that the counts fell, not by how much.
        c.ok(max(int(v) for v in counts.values()) < most, "Clear starts the counts again (%s, were %d)" % (s["heatmap.selected.counts"], most))

        # ── PNG, and File > Save Screenshot ────────────────────────────
        s = ui.press("heatmap.btn.PNG", settle=10)
        c.eq(s["heatmap.note"], "Saved screenshots/heatmap_001.png", "PNG says where it wrote")
        c.eq(png_size(os.path.join(work, "screenshots", "heatmap_001.png")), (720, 544), "the map and the three pages")
        c.ok("heatmap_002" in ui.press("heatmap.btn.PNG", settle=10)["heatmap.note"], "a second one is numbered after it")
        s = ui.key(GLFW_KEY_F12, settle=10)
        c.eq(s.get("screen.saved"), "screenshots/pom1_screen_001.png", "F12 saves the screen")
        c.eq(png_size(os.path.join(work, "screenshots", "pom1_screen_001.png")), (840, 576), "280 x 192, three pixels a dot")
        c.eq(ui.key(GLFW_KEY_F12, settle=10).get("screen.saved"), "screenshots/pom1_screen_002.png", "numbered, never overwritten")

        # ── View: options, saved ───────────────────────────────────────
        s = ui.press("heatmap.btn.View")
        s = ui.press("heatmap.view.Pages")
        c.eq(s["heatmap.pages"], "none", "View: the pages can be hidden")
        c.ok("pages=0" in s["heatmap.options"], "and the option says so")
        ui.press("heatmap.btn.addr")
        c.ok(ui.type("0300")["heatmap.mini"] != "none", "zoomed in: the minimap")
        ui.press("heatmap.btn.View")
        s = ui.press("heatmap.view.Minimap")
        c.eq(s["heatmap.mini"], "none", "View: the minimap can be hidden")
        settings = os.path.join(work, "ini", "heatmap.settings")
        c.ok(os.path.exists(settings), "the options are written to ini/heatmap.settings")
        saved = open(settings).read() if os.path.exists(settings) else ""
        c.ok("pages=0" in saved and "minimap=0" in saved, "with what was chosen (%r)" % saved.strip())

        # ── Collapsed: the CPU stops paying ────────────────────────────
        wx, wy = (float(v) for v in s["heatmap.window"].split(","))
        font = (ui.rect("heatmap.btn.Fit", s)[3] - ui.rect("heatmap.btn.Fit", s)[1])
        arrow = (wx + font * 0.5, wy + font * 0.5)
        s = ui.click(*arrow, settle=10)
        c.eq(s["heatmap.recording"], "0", "collapsed, the recording stops")
        c.ok(int(s["heatmap.drawn"]) < int(s["ui.frame"]) - 3, "and the window is not drawn")
        time.sleep(0.4)                    # sooner, the two clicks are a double-click on the title bar
        s = ui.click(*arrow, settle=10)
        c.eq(s["heatmap.recording"], "1", "expanded, it records again")
        c.eq(s["heatmap.selected.counts"] != "none", True, "the selection is still there")

    # ── A second launch: what was chosen is still chosen ────────────────
    with Ui(pom1, work, ["--show", "MemoryHeatmap"], fresh=False) as ui:
        s = ui.state(settle=30)
        c.ok("pages=0" in s["heatmap.options"] and "minimap=0" in s["heatmap.options"],
             "the options survive a restart (%s)" % s["heatmap.options"])
        c.eq(s["heatmap.pages"], "none", "the pages stay hidden")

    return c.done("ui_heatmap")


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
