#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Every public script runs live, stops three times, and goes on from its saved state.

Run A takes all its inputs in one process. Run B takes the same inputs in four, and each of the
last three begins with the state beside the ledger. The stops are drawn from the seed and the
name of the script. At the end both ledgers, both reports and both saved states have to be the
same: the comparisons are those of tests/test_native_live_saved_run.py.

  python3 scripts/run_restart_corpus.py build/bin/pineforge-live --subset
  python3 scripts/run_restart_corpus.py --libraries DIR build/bin/pineforge-live [PROBE ...]

Every script gets one line, and the table at the end counts the outcomes:

  equal         everything is the same, and every start loaded the saved state
  not saved     its state can't be saved, so every start played all inputs again; the rest is the same
  not live      the live runner doesn't take the script
  different     something differs, or a start didn't use the saved state; the runs' folder is kept
  not compared  there is no library, or the comparison itself failed; the runs' folder is kept

A library that an older converter wrote can't save its state. A name without a folder in the
corpus runs on the corpus' chart without settings. Exit 0 when at least one script is equal and
none is different or not compared.
"""
import argparse
from collections import Counter, deque
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import random
import re
import shutil
from statistics import median
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))

from corpus_trades_identity import parse_subset  # noqa: E402
from test_native_live_saved_run import (  # noqa: E402
    NOT_SAVED, Runner, bar_length, in_pieces, loaded, same_end)
from parity_paths import resolve_paths  # noqa: E402
from run_strategy import (  # noqa: E402
    DEFAULT_OHLCV, _is_corpus_metadata_key, ensure_derived, inputs_run_kwargs)

DAY = 86_400_000
OUTCOMES = ("equal", "not saved", "not live", "different", "not compared")
# Keys of inputs.json for the validator alone. run_strategy.py hands them to the script, which
# passes over a name that it doesn't have; the live runner refuses one.
NO_INPUTS = ("engine_chart_timezone",)
# What the live runner takes as --syminfo.
SYMBOL_FACTS = ("type", "currency", "basecurrency", "description", "volumetype", "mintick",
                "pointvalue", "qty_step", "mincontract", "margin_long", "margin_short")


def last_bars(chart, count):
    with chart.open() as file:
        names = next(file).strip().split(",")
        rows = [dict(zip(names, line.strip().split(","))) for line in deque(file, count)]
    return [{"ts_open": int(row["timestamp"]),
             **{name[0]: float(row[name]) for name in ("open", "high", "low", "close", "volume")}}
            for row in rows]


def period_of(bars):
    length = bar_length(bars)
    return f"{length // DAY}D" if length >= DAY else str(length // 60_000)


def chart_and_settings(probe, count):
    """The last bars of the script's chart, and its settings as the live runner takes them."""
    path = probe / "inputs.json"
    params = json.loads(path.read_text()) if path.is_file() else {}
    chart, given = inputs_run_kwargs(params, probe, DEFAULT_OHLCV)
    bars = last_bars(chart, count)
    period = given["script_tf"] or given["input_tf"] or period_of(bars)
    if period_of(bars) != period:  # A live run has the chart's own bars and no finer ones.
        bars = last_bars(DEFAULT_OHLCV, count)
    facts = {**(given["syminfo_strings"] or {}), **(given["syminfo_metadata"] or {}),
             "type": given["syminfo_type"], "mintick": given["syminfo_mintick"],
             "pointvalue": given["syminfo_pointvalue"]}
    options = ["--symbol", facts.get("tickerid", "BINANCE:ETHUSDT.P"),
               "--input-tf", period_of(bars), "--script-tf", period]
    for flag, name in (("--timezone", "syminfo_timezone"), ("--session", "syminfo_session"),
                       ("--chart-timezone", "chart_timezone")):
        if given[name]:
            options += [flag, given[name]]
    inputs = {name: value for name, value in params.items()
              if not (name.startswith("_") or name in NO_INPUTS or _is_corpus_metadata_key(name))}
    for flag, values in (("--syminfo", {name: facts.get(name) for name in SYMBOL_FACTS}),
                         ("--override", given["strategy_overrides"] or {}), ("--input", inputs)):
        for name, value in values.items():
            if value is not None:
                options += [flag, f"{name}={json.dumps(value) if isinstance(value, bool) else value}"]
    return bars, options


def start(runner):
    """What run B says when it starts with nothing new to do, and how long that takes."""
    begin = time.perf_counter()
    said, _ = runner.run("b")
    return said, time.perf_counter() - begin


def prove(arguments, probe, library, work):
    """The outcome, what there is to say about it, and the numbers of an equal run."""
    bars, options = chart_and_settings(probe, arguments.warmup + arguments.live)
    if arguments.process_memory_limit:
        options += ["--process-memory-limit", arguments.process_memory_limit]
    runner = Runner(arguments.program, library, work, bars, arguments.warmup, arguments.mode, options)
    whole = subprocess.run(runner.command("a"), cwd=work, capture_output=True, text=True)
    if whole.returncode == 1:
        return "not live", whole.stderr.strip().split("\n")[-1].replace("pineforge-live: ", "", 1), None
    if whole.returncode:
        raise RuntimeError(f"run A ended with {whole.returncode}: {whole.stderr}")
    refused = re.search(re.escape(NOT_SAVED) + "[^:]*: (.*)", whole.stderr)
    stops = sorted(random.Random(f"{arguments.seed} {probe.name}").sample(range(1, len(runner.feed)), 3))
    for begin, _, said, _ in in_pieces(runner, "b", stops):
        assert refused or not begin or loaded(begin, 0) in said, said
    same_end(runner, "b", saved=not refused)
    if refused:
        return "not saved", refused[1], None

    said, seconds = start(runner)
    assert loaded(len(runner.feed), 0) in said, said
    size, orders = len(runner.state("b")), len(runner.rows("b")["events"])
    (work / "b.state").unlink()
    _, without = start(runner)
    same_end(runner, "b")  # What it saves behind the replay is the same once more.
    return ("equal", f"stops {stops}, {orders} orders, {size} bytes of state, a start takes {seconds:.2f} s "
            f"with it and {without:.2f} s without it", (orders, size, seconds, without))


def outcome(arguments, probe):
    library = arguments.libraries / f"{probe.name}.so" if arguments.libraries else probe / "strategy.so"
    if not library.is_file():
        return "not compared", "no library", None
    work = Path(tempfile.mkdtemp(prefix=f"{probe.name}-", dir=arguments.work))
    try:
        result = prove(arguments, probe, library.resolve(), work)
    except Exception as error:
        text = " ".join(str(error).split())
        if isinstance(error, AssertionError):
            return "different", f"{text}, see {work}", None
        return "not compared", f"{type(error).__name__}: {text}, see {work}", None
    shutil.rmtree(work)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("program", type=Path, metavar="PINEFORGE_LIVE")
    parser.add_argument("probes", nargs="*", metavar="PROBE", help="default: every script of corpus/validation")
    parser.add_argument("--subset", action="store_true", help="the scripts of scripts/corpus_parity_subset.txt")
    parser.add_argument("--libraries", type=Path, metavar="DIR",
                        help="take DIR/PROBE.so instead of the strategy.so beside the script")
    parser.add_argument("--mode", choices=("bars", "ticks"), default="bars")
    parser.add_argument("--process-memory-limit", metavar="BYTES|auto", help="one limit for every run, from the runner")
    parser.add_argument("--warmup", type=int, default=2000, metavar="N", help="bars of history (2000)")
    parser.add_argument("--live", type=int, default=2000, metavar="N", help="bars that come live (2000)")
    parser.add_argument("--seed", type=int, default=1, metavar="N")
    parser.add_argument("--jobs", type=int, default=os.cpu_count(), metavar="N")
    parser.add_argument("--work", type=Path, metavar="DIR", help="where the runs write")
    arguments = parser.parse_args()
    arguments.program = arguments.program.resolve()

    validation = resolve_paths().corpus_root / "validation"
    names = arguments.probes
    if arguments.subset:
        names = [Path(name).name for name in parse_subset(
            (ROOT / "scripts/corpus_parity_subset.txt").read_text())]
    probes = ([validation / name for name in names] if names else
              sorted(script.parent for script in validation.glob("*/strategy.pine")))
    if not probes:
        parser.error(f"no scripts in {validation}: git submodule update --init --checkout corpus")
    ensure_derived()  # Before the runs begin: two of them must not write the charts at once.

    print(f"{len(probes)} scripts, {arguments.warmup} bars of history and {arguments.live} live as "
          f"{arguments.mode}, seed {arguments.seed}, {arguments.jobs} at a time", flush=True)
    results = []
    with ThreadPoolExecutor(arguments.jobs) as pool:
        for probe, result in zip(probes, pool.map(lambda probe: outcome(arguments, probe), probes)):
            results.append(result)
            print(f"{result[0]:12}  {probe.name}: {result[1]}", flush=True)

    print()
    counts = Counter(result[0] for result in results)
    for name in OUTCOMES:
        print(f"{counts[name]:5}  {name}")
        if name != "equal":
            for text, count in Counter(result[1] for result in results if result[0] == name).most_common():
                print(f"{count:12}  {text}")
        elif counts[name]:
            orders, sizes, with_it, without = zip(*(result[2] for result in results if result[2]))
            for text in (f"{orders.count(0)} of them sent no order",
                         f"the state has {median(sizes):.0f} bytes in the middle and {max(sizes)} at most",
                         f"a start takes {median(with_it):.2f} s with it and {median(without):.2f} s without it, "
                         "in the middle"):
                print(f"{'':12}  {text}")
    return 0 if counts["equal"] and not counts["different"] and not counts["not compared"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
