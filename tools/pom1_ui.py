#!/usr/bin/env python3
"""Drive the POM1 GUI from a test, and read back what its windows say.

    with Ui(pom1, workdir, ["--show", "MemoryHeatmap"]) as ui:
        ui.click(*ui.centre("heatmap.btn.Freeze"))
        assert ui.state()["heatmap.frozen"] == "1"

How it works (doc/CLI.md, `--ui-script`): POM1 is started with a script file
it polls. Each call here writes the next events to that file — POM1 reads it
the moment it appears and removes it — ending with a `dump`, whose file is
the window's state AFTER those events (src/UiProbe.h). No sleep decides
anything: a step is over when its dump exists.

The real mouse cannot interfere (`deaf`), no OS event is posted and POM1 need
not have the focus. It does need a display: `Ui` raises NoDisplay when the
window never comes up, and a test turns that into ctest's skip code (77).
"""

import os
import shutil
import subprocess
import time


class NoDisplay(Exception):
    """POM1's window did not come up (no display, no GL): skip, don't fail."""


class UiError(Exception):
    pass


class Ui:
    START_TIMEOUT = 60.0
    STEP_TIMEOUT = 30.0

    def __init__(self, pom1, workdir, args=(), env=None, fresh=True):
        self.pom1 = self._launchable(os.path.abspath(pom1))
        self.workdir = os.path.abspath(workdir)
        self.args = list(args)
        self.env = env
        self.fresh = fresh          # False: keep the work dir (a second launch of one test)
        self.proc = None
        self.step = 0
        self.log = None

    @staticmethod
    def _launchable(path):
        """A macOS bundle's binary, started by its own path, has GLFW move the
        working directory into Contents/Resources — and the work directory is
        the whole point here. The build leaves a link to it beside the bundle
        (build/POM1): started through that, the working directory stays."""
        marker = os.sep + "Contents" + os.sep + "MacOS" + os.sep
        if marker in path:
            bundle = path.split(marker)[0]
            link = os.path.join(os.path.dirname(bundle), os.path.basename(path))
            if bundle.endswith(".app") and os.path.exists(link):
                return link
        return path

    # ── life cycle ──────────────────────────────────────────────────────
    def __enter__(self):
        if self.fresh:
            shutil.rmtree(self.workdir, ignore_errors=True)
        os.makedirs(os.path.join(self.workdir, "screenshots"), exist_ok=True)
        for old in os.listdir(os.path.join(self.workdir, "screenshots")):
            if old.startswith("state_"):
                os.remove(os.path.join(self.workdir, "screenshots", old))
        self.script = os.path.join(self.workdir, "ui.script")
        self.log = open(os.path.join(self.workdir, "pom1.log"), "w")
        env = dict(os.environ)
        env.update(self.env or {})
        self.proc = subprocess.Popen(
            [self.pom1, "--ui-script", self.script, "--ui-event", "1:deaf"] + self.args,
            cwd=self.workdir, stdout=self.log, stderr=subprocess.STDOUT, env=env)
        try:
            self.state(timeout=self.START_TIMEOUT, settle=40)
        except UiError as error:
            self.close()
            raise NoDisplay(str(error))
        return self

    def __exit__(self, *exc):
        self.close()

    def close(self):
        if self.proc and self.proc.poll() is None:
            try:
                self._write(["2:quit"])
                self.proc.wait(timeout=10)
            except Exception:
                self.proc.kill()
                self.proc.wait()
        if self.log:
            self.log.close()
            self.log = None

    def tail(self, lines=30):
        with open(os.path.join(self.workdir, "pom1.log"), errors="replace") as f:
            return "".join(f.readlines()[-lines:])

    # ── one step: events, then the state after them ─────────────────────
    def _write(self, events):
        tmp = self.script + ".tmp"
        with open(tmp, "w") as f:
            f.write("\n".join(events) + "\n")
        os.replace(tmp, self.script)

    def run(self, events=(), settle=6, timeout=None, shot=None):
        """Send `events` (frames relative to now), wait `settle` frames after
        the last one, and return the windows' state as a dict."""
        timeout = timeout or self.STEP_TIMEOUT
        last = 0
        for e in events:
            frame = int(e.split(":", 1)[0])
            kind = e.split(":")[1]
            last = max(last, frame + (12 if kind in ("drag", "sdrag") else 3))
        self.step += 1
        name = "state_%04d" % self.step
        lines = list(events)
        if shot:
            lines.append("%d:shot:%s" % (last + settle, shot))
        lines.append("%d:dump:%s" % (last + settle, name))
        path = os.path.join(self.workdir, "screenshots", name + ".txt")
        self._write(lines)
        deadline = time.time() + timeout
        while not os.path.exists(path):
            if self.proc.poll() is not None:
                raise UiError("POM1 exited (code %s)\n%s" % (self.proc.returncode, self.tail()))
            if time.time() > deadline:
                raise UiError("no answer from POM1 after %.0f s\n%s" % (timeout, self.tail()))
            time.sleep(0.01)
        state = {}
        with open(path) as f:
            for line in f:
                key, _, value = line.rstrip("\n").partition("=")
                state[key] = value
        return state

    def state(self, **kw):
        return self.run([], **kw)

    def wait_still(self, key, timeout=20.0):
        """Wait until the control published under `key` has stopped moving: a
        window that has just opened (or just docked) is laid out over a few
        frames, and a rectangle read during them is a click beside the button.
        Returns the state in which it stood still."""
        deadline = time.time() + timeout
        state = self.state(settle=10)
        while time.time() < deadline:
            time.sleep(0.25)
            again = self.state(settle=10)
            still = key in again and again.get(key) == state.get(key)
            state = again
            if still:
                return state
        raise UiError("'%s' never stood still (last seen at %r)" % (key, state.get(key)))

    # ── gestures ────────────────────────────────────────────────────────
    def click(self, x, y, **kw):
        return self.run(["0:click:%.3f:%.3f" % (x, y)], **kw)

    def right_click(self, x, y, **kw):
        return self.run(["0:rclick:%.3f:%.3f" % (x, y)], **kw)

    def double_click(self, x, y, **kw):
        return self.run(["0:click:%.3f:%.3f" % (x, y), "3:click:%.3f:%.3f" % (x, y)], **kw)

    def wheel(self, x, y, lines, **kw):
        return self.run(["0:wheel:%.3f:%.3f:%g" % (x, y, lines)], **kw)

    def drag(self, x, y, x2, y2, shift=False, **kw):
        return self.run(["0:%s:%.3f:%.3f:%.3f:%.3f" % ("sdrag" if shift else "drag", x, y, x2, y2)], **kw)

    def type(self, text, enter=True, **kw):
        events = ["0:text:" + text]
        if enter:
            events.append("3:enter")
        return self.run(events, **kw)

    def key(self, glfw_key, mods=0, **kw):
        return self.run(["0:key:%d:%d" % (glfw_key, mods)], **kw)

    # ── reading rectangles ──────────────────────────────────────────────
    def rect(self, key, state=None):
        state = state if state is not None else self.state()
        value = state.get(key)
        if not value or value == "none":
            raise UiError("the window does not say where '%s' is (got %r)" % (key, value))
        return tuple(float(v) for v in value.split(","))

    def centre(self, key, state=None):
        x0, y0, x1, y1 = self.rect(key, state)
        return ((x0 + x1) / 2.0, (y0 + y1) / 2.0)

    def press(self, key, until=None, **kw):
        """Click the control the window published under `key`.

        `until(state)`: what the click is expected to make true. On a machine
        with every core saturated about one scripted click in thirty does not
        reach its button (measured; the cause is not established). With
        `until`, a click that visibly did nothing is made ONCE more, and said —
        never silently, and never for a click whose effect could not be told
        from its absence."""
        state = self.click(*self.centre(key), **kw)
        if until is not None and not until(state):
            print("pom1_ui: the click on %s did nothing; once more" % key)
            time.sleep(0.4)
            state = self.click(*self.centre(key), **kw)
        return state


class Checks:
    """Counts assertions; a failure prints and is remembered, the run goes on."""

    def __init__(self):
        self.passed = 0
        self.failed = []

    def ok(self, condition, what):
        if condition:
            self.passed += 1
        else:
            self.failed.append(what)
            print("FAIL: " + what)

    def eq(self, got, want, what):
        self.ok(got == want, "%s: got %r, want %r" % (what, got, want))

    def near(self, got, want, tolerance, what):
        self.ok(abs(got - want) <= tolerance, "%s: got %r, want %r +/- %r" % (what, got, want, tolerance))

    def done(self, name):
        print("%s: %d assertions, %d failed" % (name, self.passed + len(self.failed), len(self.failed)))
        return 1 if self.failed else 0
