#!/usr/bin/env python3
"""Verify every patch applies with EXACT context to a pristine file, and is
recognized as already-applied on a second pass.

Usage: python3 scripts/check-patches.py    (exit 0 = every patch is sound)

Why: a patch whose context only matches with fuzz can be re-applied at a
shifted offset on every CMake configure, silently duplicating its block (that
is what put 22 copies of the ADBD_NO_AUTH block into daemon/main.cpp).

Scratch files come from `git show HEAD:<path>` in the real worktree, because
.git under the aosp-* trees is a symlink into .repo/ (or absent) and resolves
to nothing in a copy.
"""
import os, re, shutil, subprocess, sys, tempfile, pathlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
# Each project's patches target the AOSP generation that project's
# fetch-aosp.sh pins (adb and fastboot moved to the 26Q2/android17-release
# pins with platform-tools 37; adbd-standalone is deliberately still on its
# 2025-03 pins). One shared ../aosp-adbd cannot be both, so CI gives every
# project its own tree and this script reads whichever one applies.
# Override with PATCH_TREES="<project>=<dir>,..." (formerly AOSP_ROOT_DIR).
TREES = {
    # fastboot's files live under system/core in every generation.
    "adb-standalone": ROOT / "aosp-adb",
    "better_fastboot": ROOT / "aosp-fastboot",
    "adbd-standalone": ROOT / "aosp-adbd",
}
for _kv in filter(None, os.environ.get("PATCH_TREES", "").split(",")):
    _proj, _, _dir = _kv.partition("=")
    TREES[_proj.strip()] = pathlib.Path(_dir.strip()).resolve()

def locate(tree, rel):
    # adb's tree holds packages/modules/adb and system/core side by side;
    # fastboot's holds only system/core, so try both layouts.
    for b in (tree / "packages/modules/adb", tree / "system/core", tree):
        if (b / rel).is_file():
            return b
    return None

def check(tree, patch_path):
    text = patch_path.read_text()
    files = set()
    for m in re.finditer(r"^(?:---|\+\+\+) ([ab])/(.+?)$", text, re.M):
        files.add(m.group(2))
    scratch = pathlib.Path(tempfile.mkdtemp(prefix="ec."))
    missing = []
    for rel in sorted(files):
        base = locate(tree, rel)
        if base is None:
            missing.append(rel); continue
        out = subprocess.run(["git", "-C", str(base), "show", f"HEAD:{rel}"],
                             capture_output=True)
        if out.returncode != 0:
            missing.append(rel + " (not in HEAD)"); continue
        dst = scratch / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(out.stdout)
    if missing:
        shutil.rmtree(scratch); return "LOCATE-FAIL", ", ".join(missing)

    def run():
        return subprocess.run(["patch", "-N", "-s", "--fuzz=0", "-r", "/dev/null",
                               "-p1", "-d", str(scratch), "-i", str(patch_path)],
                              capture_output=True, text=True)
    r1 = run(); r2 = run()
    shutil.rmtree(scratch)
    if r1.returncode == 0 and r2.returncode != 0:
        return "ok", ""
    if r1.returncode == 0:
        return "NOT-IDEMPOTENT", "second apply returned 0 (block duplicated)"
    return "NOT-EXACT", (r1.stdout + r1.stderr).strip().splitlines()[0] if (r1.stdout or r1.stderr) else f"rc={r1.returncode}"

bad = 0
for proj in ("adb-standalone", "adbd-standalone", "better_fastboot"):
    d = ROOT / proj / "patches"
    if not d.is_dir(): continue
    tree = TREES[proj]
    print(f"=== {proj} (tree: {tree}) ===")
    if not tree.is_dir():
        print(f"  MISSING-TREE     {tree} (run {proj}/scripts/fetch-aosp.sh)")
        bad += 1
        continue
    for p in sorted(d.glob("*.patch")):
        verdict, why = check(tree, p)
        print(f"  {verdict:<16} {p.name}" + (f"  -> {why}" if why else ""))
        if verdict != "ok": bad += 1
print()
print(f"{bad} problem(s)")
sys.exit(1 if bad else 0)
