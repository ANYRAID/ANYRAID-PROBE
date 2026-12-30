#!/usr/bin/env python3
# Copyright (C) 2026 ANYRAID-PROBE contributors
# This file may be distributed under the terms of the GNU GPLv3 license.
"""Prepare an isolated Klipper tree and run the probe's offline checks."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
UPSTREAM = "https://github.com/ANYRAID/ANYRAID-KLIPPER.git"
REV = "81ed9dfb42b447d9dadb189e36d51c658d5b9772"
TESTS = ROOT / "tests"
PROFILES = {
    # config stem, dictionary startup fixture, max image bytes
    "guard": ("stm32f042", None, 24576),
    "eddy": ("stm32f042-eddy", "eddy.cfg", 24576),
    "control": ("stm32f042-eddy", "eddy.cfg", 24576),
    "trial": ("stm32f042-trial", "trial.cfg", 21504),
    "trial-control": ("stm32f042-trial", "trial.cfg", 21504),
}


def run(*args, cwd=ROOT):
    subprocess.run(args, cwd=cwd, check=True)


def prepare(tree, source):
    # Only ever populate a fresh directory. Never change the input checkout.
    tree.mkdir()
    run("git", "init", "-q", cwd=tree)
    run("git", "config", "core.autocrlf", "false", cwd=tree)
    run("git", "fetch", "-q", "--no-tags", "--depth=1", source, REV, cwd=tree)
    run("git", "checkout", "-q", "--detach", REV, cwd=tree)
    for path in sorted((ROOT / "firmware/src").rglob("*")):
        if path.is_file():
            target = tree / path.relative_to(ROOT / "firmware")
            if not target.is_file():
                raise ValueError(f"Unrecognized upstream path: {target.name}")
            shutil.copyfile(path, target)
    run("git", "apply", "--whitespace=error", ROOT / "host/klippy.patch", cwd=tree)
    run("git", "diff", "--check", cwd=tree)
    print(f"Prepared Klipper {REV} with probe sources", flush=True)


def native(tree, cc, sanitize):
    flags = ["-std=gnu11", "-Wall", "-Werror", "-O2",
             "-I" + str(TESTS), "-I" + str(tree / "src")]
    if sanitize:
        flags += ["-fsanitize=undefined", "-fno-sanitize-recover=all"]
    for case in ("guard", "stepper_stop", "spi", "ldc1612"):
        modes = (0, 1) if case in ("spi", "ldc1612") else (None,)
        for trial in modes:
            exe = tree.parent / f"{case}-{trial}.exe"
            options = [] if trial is None else [
                f"-DCONFIG_STM32F042_PROBE_TRIAL={trial}"]
            run(cc, *flags, *options, TESTS / (case + ".c"), "-o", exe)
            run(exe)


def cross(tree, profile):
    config, fixture, limit = PROFILES[profile]
    data = (ROOT / "configs" / (config + ".config")).read_text()
    guard = profile not in ("control", "trial-control")
    trial = profile in ("trial", "trial-control")
    if not guard:
        data = data.replace("CONFIG_WANT_ADXL345_GUARD=y",
                            "CONFIG_WANT_ADXL345_GUARD=n")
    (tree / ".config").write_text(data)
    run("make", "olddefconfig", f"PYTHON={sys.executable}", cwd=tree)
    run("make", "-j4", f"PYTHON={sys.executable}", cwd=tree)
    out = tree / "out"
    size = (out / "klipper.bin").stat().st_size
    if not 0 < size <= limit:
        raise ValueError(f"{profile}: image size {size} outside (0, {limit}]")
    dictionary = out / "klipper.dict"
    schema = json.loads(dictionary.read_bytes())
    commands = {cmd.split()[0] for cmd in schema["commands"]}
    if (("adxl345_guard" in commands) != guard
            or ("config_ldc1612" in commands) != (profile != "guard")
            or ("PROBE_TRIAL_SECONDS" in schema["config"]) != trial
            or ("config_stepper" in commands) == trial):
        raise ValueError(f"Unexpected dictionary for {profile}")
    if trial and (schema["config"]["PROBE_TRIAL_SECONDS"] != 30
                  or commands.intersection({"queue_step", "config_endstop",
                                             "debug_write", "reset_step_clock"})):
        raise ValueError(f"Unexpected trial capability for {profile}")
    if profile == "trial":
        run(sys.executable, "-B", TESTS / "probe_trial.py", dictionary)
    if fixture:
        gcode, stream = out / "offline.gcode", out / "offline.stream"
        gcode.write_text("M115\n")
        run(sys.executable, "-B", "klippy/klippy.py", ROOT / "configs" / fixture,
            "-i", gcode, "-o", stream, "-d", dictionary, cwd=tree)
        if not stream.stat().st_size:
            raise ValueError(f"Empty file output for {profile}")
    print(f"{profile}: {size}/{limit} bytes, offline checks passed", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--klipper", type=Path,
                        help="local Git repository containing the pinned commit")
    parser.add_argument("--cc", default=os.getenv("CC", "gcc"))
    parser.add_argument("--sanitize", action="store_true", help="enable UBSan")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--cross", choices=PROFILES,
                      help="run a single ARM build instead of native tests")
    mode.add_argument("--prepare", type=Path, metavar="DEST",
                      help="prepare sources only, in a new directory")
    args = parser.parse_args()
    source = str(args.klipper.resolve(strict=True)) if args.klipper else UPSTREAM
    if args.prepare:
        prepare(args.prepare.resolve(), source)
        return
    with tempfile.TemporaryDirectory(prefix="probe-") as work:
        tree = Path(work) / "klipper"
        prepare(tree, source)
        os.environ["PROBE_BUILD"] = str(tree)
        if args.cross:
            cross(tree, args.cross)
        else:
            run(sys.executable, "-B", "-m", "unittest", "discover", "-s", "tests")
            native(tree, shutil.which(args.cc) or args.cc, args.sanitize)


if __name__ == "__main__":
    main()
