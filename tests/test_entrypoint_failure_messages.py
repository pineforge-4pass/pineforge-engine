"""What docker/entrypoint.sh tells the user about a refused script and about a failed compile.

The entrypoint is driven as a process (bash) with a stand-in converter on PYTHONPATH and a stub g++
first on PATH. The stand-in gives each finding only the fields a row names, as an older converter has
fewer, and has a diagnostics catalogue only where a row gives one.
"""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

import pytest


ENTRYPOINT = Path(__file__).resolve().parents[1] / "docker" / "entrypoint.sh"

CODEGEN = '''
import json
import os

from .errors import CompileError, Diagnostic


def _cpp():
    if "STUB_FINDINGS" in os.environ:
        raise CompileError([Diagnostic(**row) for row in json.loads(os.environ["STUB_FINDINGS"])])
    if "STUB_CPP_ROWS" in os.environ:
        return "".join(f"int pf_value_{i} = {i};\\n" for i in range(int(os.environ["STUB_CPP_ROWS"])))
    return "int pf_stand_in = 1;\\n"


def transpile(source, **kwargs):
    return _cpp()


def transpile_with_request_inventory(source, **kwargs):
    return {"cpp": _cpp(), "request_feed_inventory": {}}
'''
CATALOG = '''

def diagnostics_catalog():
    return {"codes": json.loads(os.environ["STUB_CATALOG"])}
'''
ERRORS = '''
class Diagnostic:
    def __init__(self, message, **fields):
        self.message = message
        self.__dict__.update(fields)


class CompileError(Exception):
    def __init__(self, diagnostics):
        self.diagnostics = diagnostics
        super().__init__("; ".join(d.message for d in diagnostics))
'''
GXX = '''#!/usr/bin/env bash
printf '%s' "${STUB_GXX_SAYS}" >&2
[[ -z "${STUB_GXX_KILLED:-}" ]] || kill -9 $$
exit 1
'''

ADVICE = "Replace the declaration with strategy(...) and add explicit entry/exit calls."
INDICATOR = {"message": "strategy.pine:1:1: indicator() is not a strategy", "code": "PF-E1009",
             "hint": ADVICE}
EXPLAINED = {"PF-E1009": {"explanation": "Only a strategy can be backtested."}}


def finding(number):
    return {"message": f"finding {number}", "code": f"PF-E000{number}", "hint": f"Advice {number}."}


# name: (findings, catalogue or None for a converter without one, the lines under the error line)
REFUSALS = {
    "no-finding": ([], {}, ""),
    "one": ([INDICATOR], EXPLAINED,
            f"  PF-E1009\n    advice: {ADVICE}\n    explanation: Only a strategy can be backtested.\n"),
    "four": ([finding(1), finding(2), finding(3), finding(4)],
             {f"PF-E000{n}": {"explanation": f"Explanation {n}."} for n in (1, 2, 3, 4)},
             "".join(f"  PF-E000{n}\n    advice: Advice {n}.\n    explanation: Explanation {n}.\n"
                     for n in (1, 2, 3)) + "  1 more finding not shown\n"),
    "no-advice": ([{"message": INDICATOR["message"], "code": "PF-E1009"}], EXPLAINED,
                  "  PF-E1009\n    explanation: Only a strategy can be backtested.\n"),
    "no-catalogue": ([INDICATOR], None, f"  PF-E1009\n    advice: {ADVICE}\n"),
    "no-fields": ([{"message": INDICATOR["message"]}], None, ""),
}

COMPILER_SAYS = ("strategy.cpp: In function 'int main()':\n"
                 "strategy.cpp:3:5: error: 'x' was not declared in this scope\n"
                 "strategy.cpp:4:1: error: expected ';' before '}' token\n")
OUR_FAULT = (
    "[pineforge] This is a fault of ours, not of your script: the C++ compiler refused the code that"
    " our converter wrote from it.\n"
    "[pineforge] The compiler's first error: strategy.cpp:3:5: error: 'x' was not declared in this"
    " scope\n"
    "[pineforge] Please report it at https://github.com/pineforge-4pass/pineforge-codegen-oss/issues\n"
    "[pineforge] and send your script and these versions: engine 8.8.8, codegen 9.9.9.\n")
NO_SPACE = ("/usr/bin/ld: final link failed: No space left on device\n"
            "collect2: error: ld returned 1 exit status\n")
GUARD = {"PINEFORGE_COMPILE_WALL_MS": "9007199254740990"}  # a wall that is never reached
# What g++ says when the system has killed the part of it that compiles.
KILLED = ("g++: fatal error: Killed signal terminated program cc1plus\n"
          "compilation terminated.\n")
NO_MEMORY = (
    "[pineforge] The compiler was stopped because the container has no memory left."
    " Compiling this strategy takes about 552 MiB. Give it more memory, or compile elsewhere"
    " with PINEFORGE_BUILD_ONLY=1 and bring the library here.\n")
# In a container with more than the estimate the number would send nobody anywhere.
MORE_THAN = NO_MEMORY.replace("takes about 552 MiB", "takes more than the {} MiB of this container")
A_DISK = (" With a disk for its files the compiler needs less: start the container with"
          " --mount type=volume,dst={}.\n")


class Box:
    def __init__(self, root, catalog=None):
        self.root = root
        self.indir = root / "in"
        self.prefix = root / "prefix"
        self.packages = root / "packages"
        codegen = self.packages / "pineforge_codegen"
        installed = self.packages / "pineforge_codegen-9.9.9.dist-info"
        for directory in (root / "bin", root / "tmp", self.indir, self.prefix / "include/pineforge",
                          codegen, installed):
            directory.mkdir(parents=True)
        (codegen / "__init__.py").write_text(CODEGEN + ("" if catalog is None else CATALOG))
        (codegen / "errors.py").write_text(ERRORS)
        (codegen / "cpp_allowlist.py").write_text("def check_generated_cpp(text):\n    return []\n")
        (installed / "METADATA").write_text(
            "Metadata-Version: 2.1\nName: pineforge-codegen\nVersion: 9.9.9\n")
        (self.prefix / "include/pineforge/version.h").write_text(
            '#define PINEFORGE_VERSION_STRING  "8.8.8"\n')
        (root / "bin/g++").write_text(GXX)
        (root / "bin/g++").chmod(0o755)
        # The script reads the limit of the container with cat. The one of this machine stays out of it.
        (root / "bin/cat").write_text(
            '#!/bin/sh\ncase "$1" in\n    /sys/fs/cgroup/memory*) echo "${STUB_LIMIT:-max}" ;;\n'
            f'    *) exec {shutil.which("cat")} "$@" ;;\nesac\n')
        (root / "bin/cat").chmod(0o755)
        (self.indir / "ohlcv.csv").write_text("timestamp,open,high,low,close,volume\n")

    def run(self, extra):
        env = {key: value for key, value in os.environ.items()
               if not key.startswith(("PINEFORGE_", "STUB_"))}
        env.update({"PATH": f"{self.root / 'bin'}{os.pathsep}{os.environ['PATH']}",
                    "PYTHONPATH": str(self.packages), "PYTHONDONTWRITEBYTECODE": "1",
                    "PYTHONUTF8": "1", "TMPDIR": str(self.root / "tmp"),
                    "PINEFORGE_PREFIX": str(self.prefix), "PINEFORGE_IN_DIR": str(self.indir),
                    "PINEFORGE_ALLOW_UNATTESTED_CPP": "1", **extra})
        return subprocess.run(["bash", str(ENTRYPOINT)], cwd=self.root, env=env,
                              stdin=subprocess.DEVNULL, capture_output=True, encoding="utf-8",
                              errors="replace", check=False)


@pytest.mark.parametrize("step", ["transpile-only", "selected"])
@pytest.mark.parametrize("case", REFUSALS)
def test_a_refused_script_is_told_code_advice_and_explanation(tmp_path, case, step):
    findings, catalog, below = REFUSALS[case]
    box = Box(tmp_path, catalog)
    (box.indir / "strategy.pine").write_text('//@version=6\nindicator("x")\n')
    extra = {"STUB_FINDINGS": json.dumps(findings), "STUB_CATALOG": json.dumps(catalog)}
    said = ""
    if step == "transpile-only":
        extra["PINEFORGE_TRANSPILE_ONLY"] = "1"
    else:
        extra["PINEFORGE_REPORT_POLICY"] = "selected-window/v1"
        said = "[pineforge] transpiling strategy.pine ...\n"
    result = box.run(extra)
    error = "; ".join(row["message"] for row in findings)
    assert result.returncode == 5, result.stderr
    assert result.stdout == ""
    assert result.stderr == f"{said}[pineforge] transpile error: {error}\n{below}"


@pytest.mark.parametrize("guard", [
    pytest.param({}, id="plain"),
    pytest.param(GUARD, id="guarded", marks=pytest.mark.skipif(
        sys.platform != "linux", reason="the compile guards are Linux only")),
])
@pytest.mark.parametrize("source,says,below", [
    ("strategy.pine", COMPILER_SAYS, OUR_FAULT),
    ("strategy.cpp", COMPILER_SAYS, ""),
    ("strategy.pine", "virtual memory exhausted: Cannot allocate memory\n", ""),
], ids=["converter-code", "mounted-code", "no-error-named"])
def test_only_a_failed_compile_of_converter_code_is_called_our_fault(tmp_path, source, says, below,
                                                                     guard):
    box = Box(tmp_path)
    (box.indir / source).write_text("//@version=6\nstrategy('x')\n")
    result = box.run({"STUB_GXX_SAYS": says, **guard})
    assert result.returncode == 3, result.stderr
    assert result.stdout == ""
    assert result.stderr.endswith(
        f"[pineforge] compiling strategy.cpp ...\n{says}[pineforge] compile failed\n{below}"), (
        result.stderr)


@pytest.mark.parametrize("guard", [
    pytest.param({}, id="plain"),
    pytest.param(GUARD, id="guarded", marks=pytest.mark.skipif(
        sys.platform != "linux", reason="the compile guards are Linux only")),
])
@pytest.mark.parametrize("source,below", [("strategy.pine", NO_MEMORY), ("strategy.cpp", "")],
                         ids=["converter-code", "mounted-code"])
@pytest.mark.parametrize("killed", ["a-part-that-g++-names", "g++-itself"])
def test_a_compiler_killed_for_memory_is_not_called_our_fault(tmp_path, killed, source, below, guard):
    box = Box(tmp_path)
    (box.indir / source).write_text("//@version=6\nstrategy('x')\n")
    itself = killed == "g++-itself"
    result = box.run({"STUB_GXX_SAYS": "" if itself else KILLED,
                      **({"STUB_GXX_KILLED": "1"} if itself else {}), **guard})
    assert result.returncode == 3, result.stderr
    assert result.stdout == ""
    assert result.stderr.endswith(f"[pineforge] compile failed\n{below}"), result.stderr
    assert "fault of ours" not in result.stderr


@pytest.mark.parametrize("guard", [
    pytest.param({}, id="plain"),
    pytest.param(GUARD, id="guarded", marks=pytest.mark.skipif(
        sys.platform != "linux", reason="the compile guards are Linux only")),
])
@pytest.mark.parametrize("limit,disk", [("1073741824", True), ("max", False)], ids=["a-limit", "no-limit"])
def test_a_compiler_killed_without_a_disk_is_told_of_one(tmp_path, limit, disk, guard):
    """In a container with a limit the compiler puts into files what has no room, if they lie on a disk. The library
    for that isn't in this box, so it is as in a container without a disk."""
    box = Box(tmp_path)
    (box.indir / "strategy.pine").write_text("//@version=6\nstrategy('x')\n")
    result = box.run({"STUB_GXX_SAYS": KILLED, "STUB_LIMIT": limit, **guard})
    assert result.returncode == 3, result.stderr
    below = MORE_THAN.format(1024)[:-1] + A_DISK.format(box.root / "tmp") if disk else NO_MEMORY
    assert result.stderr.endswith(f"[pineforge] compile failed\n{below}"), result.stderr


@pytest.mark.parametrize("guard", [
    pytest.param({}, id="plain"),
    pytest.param(GUARD, id="guarded", marks=pytest.mark.skipif(
        sys.platform != "linux", reason="the compile guards are Linux only")),
])
def test_a_small_container_gets_the_strategy_estimate_before_and_after_a_kill(tmp_path, guard):
    box = Box(tmp_path)
    (box.indir / "strategy.pine").write_text("//@version=6\nstrategy('x')\n")

    def compile_with(rows, limit):
        result = box.run({"STUB_CPP_ROWS": str(rows), "STUB_LIMIT": str(limit),
                          "STUB_GXX_SAYS": KILLED, **guard})
        assert (result.returncode, result.stdout) == (3, ""), result.stderr
        before, started, after = result.stderr.partition("[pineforge] compiling strategy.cpp ...\n")
        # The warning must not stop the compile: the diagnostic comes from g++.
        assert started and after.startswith(f"{KILLED}[pineforge] compile failed\n"), result.stderr
        assert "fault of ours" not in after
        return before, after

    # Same Pine and limit; only the size of the converter's output changes.
    estimates = []
    for rows in (20_000, 80_000):
        before, after = compile_with(rows, 448 << 20)
        warning = re.findall(r"Compiling this strategy takes about (\d+) MiB; "
                             r"this container may use 448 MiB\.", before, re.IGNORECASE)
        assert len(warning) == 1 and "PINEFORGE_BUILD_ONLY=1" in before, before
        estimates.append(int(warning[0]))
        assert f"about {warning[0]} mib" in after.lower(), after
        room = (estimates[-1] * 11 + 9) // 10
        assert f"Give it {room} MiB" in before
        just_short, _ = compile_with(rows, (room << 20) - 1)
        enough, _ = compile_with(rows, room << 20)
        assert "Compiling this strategy" in just_short
        assert "Compiling this strategy" not in enough
    assert 448 < estimates[0] < estimates[1]

    for limit in (64 << 30, "max"):
        before, _ = compile_with(80_000, limit)
        assert before == "[pineforge] transpiling strategy.pine ...\n"


def test_an_image_that_can_write_nowhere_says_what_helps(tmp_path):
    box = Box(tmp_path)
    (box.indir / "strategy.pine").write_text("//@version=6\nstrategy('x')\n")
    nowhere = box.root / "nowhere"
    result = box.run({"TMPDIR": str(nowhere)})
    assert (result.returncode, result.stdout) == (1, ""), result.stderr
    assert result.stderr.splitlines()[-1] == (
        f"[pineforge] the image can't write in {nowhere}: start the container with"
        f" --mount type=volume,dst={nowhere}")


@pytest.mark.skipif(sys.platform != "linux", reason="/dev/shm and the compile guards are Linux only")
@pytest.mark.parametrize("guard", [{}, GUARD], ids=["plain", "guarded"])
@pytest.mark.parametrize("in_memory", [True, False], ids=["files-in-memory", "files-on-a-disk"])
def test_a_folder_without_space_is_named_and_not_called_our_fault(tmp_path, in_memory, guard):
    box = Box(tmp_path)
    (box.indir / "strategy.pine").write_text("//@version=6\nstrategy('x')\n")
    place = {"PINEFORGE_WORK_FILES": "memory"} if in_memory else {}
    result = box.run({"STUB_GXX_SAYS": NO_SPACE, **place, **guard})
    folder, helps = ("/dev/shm", "start the container with --shm-size=256m") if in_memory else (
        box.root / "tmp", "free some space there, or name another folder in TMPDIR")
    assert result.returncode == 3, result.stderr
    assert result.stdout == ""
    assert result.stderr.endswith(
        f"[pineforge] compiling strategy.cpp ...\n{NO_SPACE}[pineforge] compile failed\n"
        "[pineforge] The compiler found no space for a file. Its own files lie in "
        f"{folder}: {helps}.\n"), result.stderr
