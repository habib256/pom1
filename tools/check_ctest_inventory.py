#!/usr/bin/env python3
"""check_ctest_inventory.py <build-dir> -- fail when a listed test is not REGISTERED.

A test that runs and skips is check_ctest_skips.py's business. This one catches
the test that is not there at all. tests/CMakeLists.txt registers whole blocks
conditionally -- thirteen under `if(Python3_FOUND)` alone, Klaus under a
download check -- so a configure that misses Python drops architecture_check,
resource_probes_sync and the seven card harnesses together, and every remaining
test is green.

tools/ctest_registered.txt is the list: one name per line, optionally followed
by the platforms it is required on (`linux`, `macos`, `windows`; none = all).
It is a RATCHET: it grows when a test is added, and a name leaves it only in
the commit that deletes the test.

  tools/check_ctest_inventory.py build
  tools/check_ctest_inventory.py build -C Release   # multi-config generator (MSVC)
  tools/check_ctest_inventory.py build --update     # add newly registered names
  tools/check_ctest_inventory.py --self-test
"""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
LIST = os.path.join(HERE, "ctest_registered.txt")
NAME_LINE = re.compile(r"^\s*Test\s+#\d+:\s+(\S+)\s*$")


def platform():
    if sys.platform.startswith("linux"):
        return "linux"
    if sys.platform == "darwin":
        return "macos"
    if sys.platform in ("win32", "cygwin"):
        return "windows"
    return "other"


def parse_list(text):
    """-> {name: set(platforms) or empty set for 'everywhere'}"""
    out = {}
    for raw in text.splitlines():
        line = raw.split("#", 1)[0].split()
        if line:
            out[line[0]] = set(line[1:])
    return out


def required(entries, plat):
    return {n for n, plats in entries.items() if not plats or plat in plats}


def parse_ctest_n(text):
    return {m.group(1) for m in map(NAME_LINE.match, text.splitlines()) if m}


def registered(build_dir, config=None):
    # -C matters under a multi-config generator (MSVC): the CI jobs there run
    # `ctest -C Release`, and the listing should be asked the same question.
    cmd = ["ctest", "-N", "--test-dir", build_dir]
    if config:
        cmd += ["-C", config]
    proc = subprocess.run(cmd,
                          capture_output=True, text=True, encoding="utf-8",
                          errors="replace", check=False)
    if proc.returncode != 0:
        raise RuntimeError("ctest -N failed:\n" + proc.stdout + proc.stderr)
    return parse_ctest_n(proc.stdout)


def self_test():
    entries = parse_list("# c\nalpha\nbeta linux   # why\ngamma macos windows\n\n")
    assert entries == {"alpha": set(), "beta": {"linux"}, "gamma": {"macos", "windows"}}
    assert required(entries, "linux") == {"alpha", "beta"}
    assert required(entries, "macos") == {"alpha", "gamma"}
    assert required(entries, "other") == {"alpha"}
    names = parse_ctest_n("Test project /x\n  Test   #1: alpha\n  Test #120: beta_2\n\nTotal Tests: 2\n")
    assert names == {"alpha", "beta_2"}
    print("check_ctest_inventory: self-test passed")


def main(argv):
    if len(argv) >= 2 and argv[1] == "--self-test":
        self_test()
        return 0
    if len(argv) < 2:
        print(__doc__, file=sys.stderr)
        return 2
    try:
        config = argv[argv.index("-C") + 1] if "-C" in argv[:-1] else None
        have = registered(argv[1], config)
    except (RuntimeError, OSError) as exc:
        print(f"check_ctest_inventory: {exc}", file=sys.stderr)
        return 2
    with open(LIST, encoding="utf-8") as fh:
        text = fh.read()
    entries = parse_list(text)

    if "--update" in argv:
        new = sorted(have - set(entries))
        if new:
            with open(LIST, "a", encoding="utf-8") as fh:
                if not text.endswith("\n"):
                    fh.write("\n")
                fh.write("".join(n + "\n" for n in new))
        print(f"check_ctest_inventory: {len(new)} name(s) added")
        return 0

    missing = sorted(required(entries, platform()) - have)
    for name in missing:
        print(f"NOT REGISTERED  {name}")
    if missing:
        print(f"check_ctest_inventory: FAILED -- {len(missing)} listed test(s) are not "
              "registered with ctest (a configure-time condition dropped them)")
        return 1
    unlisted = sorted(have - set(entries))
    if unlisted:
        # Not a failure: the list may lag a new test by a commit. Said out loud
        # so the lag is short.
        print("check_ctest_inventory: registered but not listed (run --update): "
              + " ".join(unlisted))
    print(f"check_ctest_inventory: {len(have)} registered, every listed test present")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
