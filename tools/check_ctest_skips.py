#!/usr/bin/env python3
"""check_ctest_skips.py <ctest-console-log> -- fail when a test SKIPPED.

Twenty-two tests return 77 when something they need is absent: cc65, a card
fixture, a toolchain. That is right on a contributor's machine -- the emulator
lane must be green with no cc65 -- and wrong on the CI job that installs cc65
and carries every fixture: there, a skip is coverage that silently stopped
running, and a green suite hides it.

ctest reports a skip in exactly one place, its console output:

    17/158 Test  #17: sdcard_os_commands ........***Skipped   0.02 sec

so the CI step tees that output to a file and hands it here.

  tools/check_ctest_skips.py ctest-console.log [--allow tools/ctest_allowed_skips.txt]
  tools/check_ctest_skips.py --self-test

The allow-list holds the deliberate ones, one test name per line, `#` comments.
A name in the list that did NOT skip is reported too (and fails): an allowance
nobody needs any more is how the list rots into a blanket excuse.
"""
import os
import re
import sys
import tempfile

SKIP_LINE = re.compile(r"Test\s+#\d+:\s+(\S+)\s.*\*\*\*Skipped")
RAN_LINE = re.compile(r"Test\s+#\d+:\s+(\S+)\s")


def read_allow(path):
    names = set()
    if not path:
        return names
    with open(path, encoding="utf-8") as fh:
        for raw in fh:
            line = raw.split("#", 1)[0].strip()
            if line:
                names.add(line.split()[0])
    return names


def check(console_text, allowed):
    """-> (unexpected skips, stale allowances), both sorted."""
    skipped, ran = set(), set()
    for line in console_text.splitlines():
        m = RAN_LINE.search(line)
        if m:
            ran.add(m.group(1))
        m = SKIP_LINE.search(line)
        if m:
            skipped.add(m.group(1))
    unexpected = sorted(skipped - allowed)
    # Only a test that actually RAN in this log can prove its allowance stale;
    # a lane-filtered run (-L emulator) must not indict the other lane's names.
    stale = sorted((allowed & ran) - skipped)
    return unexpected, stale


def self_test():
    ok = "1/2 Test  #1: alpha ...........   Passed    0.10 sec\n"
    sk = "2/2 Test  #2: beta ............***Skipped   0.01 sec\n"
    assert check(ok, set()) == ([], [])
    assert check(ok + sk, set()) == (["beta"], [])
    assert check(ok + sk, {"beta"}) == ([], [])
    assert check(ok, {"alpha"}) == ([], ["alpha"])      # allowance not needed
    assert check(ok, {"gamma"}) == ([], [])             # not run here: no verdict
    with tempfile.TemporaryDirectory() as tmp:
        p = os.path.join(tmp, "allow.txt")
        with open(p, "w", encoding="utf-8") as fh:
            fh.write("# why\nbeta   # needs a display\n\n")
        assert read_allow(p) == {"beta"}
    print("check_ctest_skips: self-test passed")


def main(argv):
    if len(argv) >= 2 and argv[1] == "--self-test":
        self_test()
        return 0
    if len(argv) < 2:
        print(__doc__, file=sys.stderr)
        return 2
    allow_path = None
    if "--allow" in argv:
        allow_path = argv[argv.index("--allow") + 1]
    try:
        with open(argv[1], encoding="utf-8", errors="replace") as fh:
            text = fh.read()
    except OSError as exc:
        print(f"check_ctest_skips: {exc}", file=sys.stderr)
        return 2
    if not RAN_LINE.search(text):
        print("check_ctest_skips: no ctest result line in the log -- "
              "was ctest's output really teed into it?", file=sys.stderr)
        return 2
    unexpected, stale = check(text, read_allow(allow_path))
    for name in unexpected:
        print(f"SKIPPED  {name}")
    for name in stale:
        print(f"STALE    {name}: allowed to skip, but it ran -- drop it from the allow-list")
    if unexpected or stale:
        print("check_ctest_skips: FAILED -- on this job a skip is lost coverage")
        return 1
    print("check_ctest_skips: no unexpected skips")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
