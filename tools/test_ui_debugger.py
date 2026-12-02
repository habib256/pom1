#!/usr/bin/env python3
"""ui_debugger -- the CPU Debug Console's command row, driven in the real window.

A ten-byte program (LDA #$41 / JSR ECHO / loop: INC $10 / JMP loop) runs;
the test stops it, steps it, steps over, runs it again and asks for a Run
Back that must be refused — reading the state, the PC and the cycle count
the console publishes (src/UiProbe.h). Then the listing is given an ACME
report and must show source lines. See tools/pom1_ui.py.

Exit codes: 0 pass, 1 fail, 77 skip (no display / no binary).
usage: test_ui_debugger.py <POM1 binary> <work dir>
"""

import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pom1_ui import Checks, NoDisplay, Ui, UiError  # noqa: E402

PROGRAM = "0300: A9 41 20 EF FF E6 10 4C 05 03\n"
REPORT = (
    "\n; ******** Source: demo.a\n"
    "     1                          ; demo\n"
    "     2                          \t*= $0300\n"
    "     3  0300 a941               start\tlda #$41\n"
    "     4  0302 20efff             \tjsr $ffef\n"
    "     5  0305 e610               loop\tinc $10\n"
    "     6  0307 4c0503             \tjmp loop\n"
)


def run(pom1, work):
    c = Checks()
    work = os.path.abspath(work)
    os.makedirs(os.path.dirname(work), exist_ok=True)
    base = os.path.join(os.path.dirname(work), os.path.basename(work))
    with open(base + "_demo.txt", "w") as f:
        f.write(PROGRAM)
    with open(base + "_demo.rep", "w") as f:
        f.write(REPORT)
    args = ["--load", "0300:" + base + "_demo.txt", "--run", "0300", "--source-map", base + "_demo.rep",
            "--show", "Debugger"]      # and nothing else: a floating window would lie over the console

    def console(state):
        return state["debugger.state"], int(state["debugger.pc"], 16), int(state["debugger.cycles"])

    with Ui(pom1, work, args) as ui:
        # The console docks, then the windows --show opens settle around it:
        # wait until its command row has stopped moving before aiming at it.
        s = ui.state(settle=30)
        deadline = time.time() + 20.0
        while time.time() < deadline:
            time.sleep(0.3)
            again = ui.state(settle=10)
            still = again.get("debugger.btn.RunStop") == s.get("debugger.btn.RunStop") and \
                again.get("debugger.drawn") == again.get("ui.frame")
            s = again
            if still:
                break
        print("display %s, Run/Stop at %s" % (s.get("ui.display"), s.get("debugger.btn.RunStop")))
        # A console that does not fit this display cannot be clicked: say so
        # and skip, rather than report clicks that landed nowhere.
        width, height = (float(v) for v in s["ui.display"].split(","))
        x0, y0, x1, y1 = ui.rect("debugger.btn.Reset", s)
        if x1 > width or y1 > height:
            raise NoDisplay("the console's command row is off this %dx%d display" % (width, height))
        c.eq(s["debugger.state"], "RUNNING", "the program runs")
        c.eq(s.get("debugger.sourceLines"), "4", "--source-map: the ACME report's four assembled lines")

        # ── Stop: the same button, the state in its slot ────────────────
        before = ui.rect("debugger.btn.RunStop", s)
        s = ui.press("debugger.btn.RunStop", settle=10)
        state, pc, cycles = console(s)
        c.eq(state, "STOPPED", "Stop stops it")
        c.ok(pc in (0x0305, 0x0307), "inside its loop ($%04X)" % pc)
        c.eq(ui.rect("debugger.btn.RunStop", s), before, "and the row did not move when the state changed")
        c.eq(console(ui.state(settle=20))[2], cycles, "stopped: the cycle count stands still")

        # ── Step, Step Over ─────────────────────────────────────────────
        time.sleep(0.4)
        s = ui.press("debugger.btn.Step", settle=10)
        _, pc2, cycles2 = console(s)
        c.ok(pc2 != pc and pc2 in (0x0305, 0x0307), "Step moves to the loop's other instruction ($%04X)" % pc2)
        c.ok(cycles2 - cycles in (3, 5), "and costs that instruction's cycles (%d)" % (cycles2 - cycles))
        time.sleep(0.4)
        s = ui.press("debugger.btn.Step", settle=10)
        c.eq(console(s)[1], pc, "a second Step closes the loop")
        c.eq(console(s)[2] - cycles, 8, "INC zp + JMP: eight cycles")
        time.sleep(0.4)
        s = ui.press("debugger.btn.Over", settle=20)
        c.eq(console(s)[0], "STOPPED", "Step Over ends stopped")
        c.eq(console(s)[1], pc2, "one instruction further")

        # ── Run Back with no timeline: refused, nothing moves ───────────
        time.sleep(0.4)
        here = console(s)
        s = ui.press("debugger.btn.RunBack", settle=10)
        c.eq(console(s), here, "Run Back without the rewind timeline changes nothing")
        time.sleep(0.4)
        s = ui.press("debugger.btn.Back", settle=10)
        c.eq(console(s), here, "nor does Step Back")

        # ── Run again ───────────────────────────────────────────────────
        time.sleep(0.4)
        s = ui.press("debugger.btn.RunStop", settle=20)
        c.eq(s["debugger.state"], "RUNNING", "Run runs it")
        c.ok(console(s)[2] > here[2], "the cycles count again")
        c.ok("PC=" in s["debugger.registers"] and "A=41" in s["debugger.registers"], "the registers row (%s)" % s["debugger.registers"])
    return c.done("ui_debugger")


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
