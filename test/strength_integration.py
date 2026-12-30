#!/usr/bin/env python3
"""Run PowerStrength ACS integration checks against a locally built engine.

Usage: python strength_integration.py ENGINE ACC IWAD WORK_PARENT
ACC must have its standard ACS headers alongside the executable. WORK_PARENT
must be a writable build directory; only this run's unique directory is removed.
"""

import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import time
import uuid


ROOT = Path(__file__).resolve().parent.parent
EDF = """
powereffect TestAddStrength { duration 2 type PowerStrength +additivetime +overridesself }
powereffect TestShortStrength { duration 2 type PowerStrength +overridesself }
powereffect TestNoOverride { duration 10 type PowerStrength }
powereffect TestPermanent { duration 2 type PowerStrength +permanent +overridesself }
"""
EXPECTED_TIMED = {
    "TEST_STOCK": -1, "TEST_STOCK_REPEAT": -1, "TEST_STOCK_AFTER": -1,
    "TEST_KEEP_SMALL": 100, "TEST_KEEP_LARGE": 200, "TEST_SET_NOEXTEND": 125,
    "TEST_TAKE": 100, "TEST_KEEP_INFINITE": -1, "TEST_CLEAR_INFINITE": 0,
    "TEST_ADDITIVE": 210, "TEST_EFFECT_KEEP": 210, "TEST_EFFECT_SET": 70,
    "TEST_EFFECT_TICK": 60, "TEST_NO_OVERRIDE": 350, "TEST_PERMANENT": -1,
    "TEST_EXPIRED": 0,
}
EXPECTED_LEGACY = {key: (-1 if key != "TEST_CLEAR_INFINITE" else 0)
                   for key in EXPECTED_TIMED}


def wad_lumps(path):
    data = path.read_bytes()
    _, count, offset = struct.unpack_from("<4sII", data)
    for i in range(count):
        start, length, name = struct.unpack_from("<II8s", data, offset + i * 16)
        yield name.rstrip(b"\0").decode("ascii"), data[start:start + length]


def write_wad(path, behavior, timed, delta):
    source = dict(wad_lumps(ROOT / "test" / "BleedingSectorPortal.wad"))
    edf = ("gameproperties { game.timedstrength = true }\n" if timed else "") + EDF + delta
    lumps = [("MAP01", b""), ("TEXTMAP", source["TEXTMAP"]),
             ("BEHAVIOR", behavior), ("ZNODES", source["ZNODES"]),
             ("ENDMAP", b""), ("ESTRINGS", edf.encode("ascii"))]
    result = bytearray(b"PWAD" + bytes(8))
    directory = []
    for name, data in lumps:
        directory.append((len(result), len(data), name.encode("ascii").ljust(8, b"\0")))
        result.extend(data)
    offset = len(result)
    for entry in directory:
        result.extend(struct.pack("<II8s", *entry))
    struct.pack_into("<II", result, 4, len(directory), offset)
    path.write_bytes(result)


def run_game(engine, iwad, work, name, expected):
    log = work / "console.log"
    log.unlink(missing_ok=True)
    script = work / "run.csc"
    script.write_text('i_showendoom 0\nopenlog "{}"\n'.format(log), encoding="utf-8")
    env = os.environ.copy()
    env.update(SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
    args = [str(engine), "-iwad", str(iwad), "-user", str(work / "user"),
            "-demolog", str(work / "demolog.txt"), "-file", str(work / (name + ".wad")),
            "-warp", "1", "-exec", str(script), "-nocscload", "-nosound", "-nodraw", "-noblit"]
    output = work / "output.log"
    text = ""
    with output.open("wb") as stream:
        process = subprocess.Popen(args, cwd=engine.parent, env=env,
                                   stdout=stream, stderr=subprocess.STDOUT)
        try:
            deadline = time.monotonic() + 25
            while time.monotonic() < deadline:
                if log.exists():
                    text = log.read_text(encoding="utf-8", errors="replace")
                    if "TEST_DONE" in text:
                        break
                if process.poll() is not None:
                    break
                time.sleep(0.05)
        finally:
            if process.poll() is None:
                process.terminate()
            process.wait(timeout=10)
    if "TEST_DONE" not in text:
        raise RuntimeError(f"{name}: game did not complete ACS script\n{text[-2000:]}\n"
                           + output.read_text(encoding="utf-8", errors="replace")[-2000:])
    actual = {}
    for line in text.splitlines():
        key, sep, value = line.partition("=")
        if sep and key in expected:
            actual[key] = int(value)
    if actual != expected:
        raise AssertionError(f"{name}: expected {expected}, got {actual}")
    print(f"{name}: passed")


def main():
    if len(sys.argv) != 5:
        raise SystemExit(__doc__)
    engine, acc, iwad, parent = (Path(arg).resolve() for arg in sys.argv[1:])
    parent.mkdir(parents=True, exist_ok=True)
    work = parent / ("strength-integration-" + uuid.uuid4().hex)
    work.mkdir()
    try:
        for directory in ("doom", "doom2", "shots"):
            (work / "user" / directory).mkdir(parents=True)
        behavior = work / "behavior.bin"
        subprocess.run([str(acc), "-i", str(acc.parent), str(ROOT / "test" / "strength_integration.acs"),
                        str(behavior)], check=True, timeout=30)
        cases = [
            ("timed", True, "",
             dict(EXPECTED_TIMED, TEST_STOCK=35, TEST_STOCK_REPEAT=35, TEST_STOCK_AFTER=0)),
            ("legacy", False, "", EXPECTED_LEGACY),
            ("duration_delta", True, "\npowerdelta { name Berserk duration 2 }\n",
             dict(EXPECTED_TIMED, TEST_STOCK=70, TEST_STOCK_REPEAT=70, TEST_STOCK_AFTER=20)),
            ("permanent_delta", True, "\npowerdelta { name Berserk +permanent }\n", EXPECTED_TIMED),
        ]
        for name, timed, delta, expected in cases:
            write_wad(work / (name + ".wad"), behavior.read_bytes(), timed, delta)
            run_game(engine, iwad, work, name, expected)
    finally:
        shutil.rmtree(work)


if __name__ == "__main__":
    main()
