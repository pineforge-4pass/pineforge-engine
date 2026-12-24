#!/usr/bin/env python3
"""Writes src/function_order.txt: the library's functions that work on a bar, in the
order in which the linker is to put them (CMakeLists.txt, "The functions of a bar
side by side").

    python3 scripts/make_function_order.py --build build -- PROGRAM ARGUMENT... [-- once PROGRAM ...]

{bars} in a command stands for its number of bars. Every command runs twice under
callgrind, with 2000 and with 4000 bars, so what a run does only once falls out of
the difference. All programs count the same, however much work a bar is for them.

A function goes behind the one that calls it most, as long as their group stays
small; the groups with the most work a byte come first. No result depends on the
order. A list that is out of date costs speed and nothing else.

Behind them stands every other function that one of the programs runs at all, at its
start or its end. That costs memory, not time: Linux brings code in by 64 KB, so each
function that stands alone takes that much. A command that begins with the word `once`
runs once, with 2000 bars, and counts for this second part only.
"""
import argparse
import collections
import concurrent.futures
import itertools
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BARS = (2000, 4000)
EDGE = 64           # bytes: every function starts on such an edge
GROUP = 64 * 1024   # bytes: no group of functions grows larger
THIN = 8            # a busy group takes in none that has so many times less work a byte
SELDOM = 1e-5       # of a program's work: a function below that stays where it is

# A function in `objdump -t`: its section behind ".text.", its size, its name.
FUNCTION = re.compile(r"^[0-9a-f]+ .{6}F \.text\.(\S+)\t([0-9a-f]+) (?:\.\w+ )?(\S+)$")


def told(argv: list[str]) -> str:
    done = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if done.returncode:
        sys.exit(f"{argv[0]}: exit code {done.returncode}\n{done.stderr[-2000:]}")
    return done.stdout


def functions(build: Path) -> tuple[dict[str, int], dict[str, str]]:
    """The size of each function, and for each name the one that its section goes by: a
    constructor has two names. Read in the objects, as the library's own sections may
    have been renamed already."""
    objects = sorted(str(item) for item in (build / "CMakeFiles/pineforge.dir").rglob("*.o"))
    if not objects:
        sys.exit(f"{build}: not a build folder of the library")
    size: dict[str, int] = {}
    stands: dict[str, str] = {}
    for match in filter(None, map(FUNCTION.match, told(["objdump", "-t", *objects]).splitlines())):
        section, length, name = match.groups()
        stands[name] = section
        size[section] = max(size.get(section, 0), (int(length, 16) + EDGE - 1) // EDGE * EDGE)
    return size, stands


def read_profile(lines) -> tuple[collections.Counter, collections.Counter]:
    """Work by function, and calls by (caller, callee), out of one callgrind file."""
    work, calls = collections.Counter(), collections.Counter()
    here = callee = None
    after_call = False
    for line in lines:
        if line.startswith("fn="):
            here = line[3:].strip()
        elif line.startswith("cfn="):
            callee = line[4:].strip()
        elif line.startswith("calls="):
            calls[here, callee] += int(line[6:].split()[0])
            after_call = True
        elif line[:1].isdigit():
            if after_call:
                after_call = False   # what the callee spent, counted there already
            else:
                work[here] += int(line.split()[-1])
    return work, calls


def watched(command: list[str], bars: int) -> tuple[collections.Counter, collections.Counter]:
    with tempfile.TemporaryDirectory() as folder:
        out = Path(folder, "out")
        told(["valgrind", "--tool=callgrind", "--demangle=no", "--compress-strings=no", "--compress-pos=no",
              f"--callgrind-out-file={out}"] + [word.replace("{bars}", str(bars)) for word in command])
        with out.open(errors="replace") as lines:
            return read_profile(lines)


def a_bar(runs, stands: dict[str, str]) -> tuple[collections.Counter, collections.Counter]:
    """Work and calls of a bar over all programs, each program's work adding up to 1.
    Only the library's functions: what libc and the programs do has no place here."""
    work, calls = collections.Counter(), collections.Counter()
    for small, large in runs:
        whole = sum(large[0].values()) - sum(small[0].values())
        for name, number in large[0].items():
            if name in stands:
                work[stands[name]] += max(0, number - small[0][name]) / whole
        for (caller, callee), number in large[1].items():
            if caller in stands and callee in stands and stands[caller] != stands[callee]:
                calls[stands[caller], stands[callee]] += max(0, number - small[1][caller, callee]) / whole
    return work, calls


def ordered(work, calls, size: dict[str, int], seldom: float) -> list[str]:
    hot = {name: share for name, share in work.items() if share > seldom and size.get(name)}
    callers = collections.defaultdict(list)
    for (caller, callee), number in calls.items():
        if number and caller in hot and callee in hot:
            callers[callee].append((number, caller))
    head = {name: name for name in hot}
    group = {name: [name] for name in hot}
    weight, length = dict(hot), {name: size[name] for name in hot}
    for name in sorted(hot, key=lambda one: (-hot[one], one)):
        if not callers[name]:
            continue
        first, second = head[max(callers[name])[1]], head[name]
        joined = length[first] + length[second]
        if first == second or joined > GROUP:
            continue
        if weight[first] / length[first] > THIN * (weight[first] + weight[second]) / joined:
            continue
        group[first] += group.pop(second)
        weight[first] += weight[second]
        length[first] = joined
        for member in group[first]:
            head[member] = first
    return [name for first in sorted(group, key=lambda one: (-weight[one] / length[one], one)) for name in group[first]]


def run_once(runs, stands: dict[str, str], size: dict[str, int], order: list[str]) -> list[str]:
    """Every function that one of the runs calls at all and that isn't in the order yet.
    Those that the same programs call stand together, the first program's in front."""
    called = [{stands[name] for name in work if name in stands} for work, _ in runs]
    more = {name for names in called for name in names if size.get(name)}.difference(order)
    return sorted(more, key=lambda one: ([one not in names for names in called], one))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Write the order of the functions a bar runs through.")
    parser.add_argument("--build", type=Path, required=True, help="the build folder of the library")
    parser.add_argument("--out", type=Path, default=ROOT / "src/function_order.txt")
    parser.add_argument("commands", nargs=argparse.REMAINDER, help="-- PROGRAM ARGUMENT... [-- once PROGRAM ...]")
    args = parser.parse_args(argv)
    commands: list[list[str]] = []
    for word in args.commands:
        if word == "--":
            commands.append([])
        elif commands:
            commands[-1].append(word)
        else:
            parser.error(f"{word}: every program stands behind a --")
    once = [command[1:] for command in commands if command[:1] == ["once"]]
    commands = [command for command in commands if command[:1] != ["once"]]
    if not commands or not all(commands + once):
        parser.error("no program behind --")
    if not shutil.which("valgrind"):
        parser.error("valgrind is not installed")

    size, stands = functions(args.build)
    with concurrent.futures.ThreadPoolExecutor() as pool:
        pairs = [[pool.submit(watched, command, bars) for bars in BARS] for command in commands]
        others = [pool.submit(watched, command, BARS[0]) for command in once]
        runs = [[run.result() for run in pair] for pair in pairs]
        rest = [run.result() for run in others]
    work, calls = a_bar(runs, stands)
    order = ordered(work, calls, size, SELDOM * len(commands))
    more = run_once([run for pair in runs for run in pair] + rest, stands, size, order)
    lines = args.out.read_text().splitlines() if args.out.exists() else []
    head = list(itertools.takewhile(lambda line: line.startswith("#"), lines))
    args.out.write_text("\n".join(head + order + ["# Behind this line: what a run needs only once."] + more) + "\n")
    print(f"{len(order)} functions, {sum(size[name] for name in order) / 1024:.0f} KB, "
          f"{100 * sum(work[name] for name in order) / len(commands):.0f} % of all work; "
          f"{len(more)} more that run once, {sum(size[name] for name in more) / 1024:.0f} KB")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
