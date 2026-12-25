# SPDX-License-Identifier: Apache-2.0
"""The memory of a live run, as the system saw it at its peak.

usage: test_native_live_memory.py CASE native|pine pineforge-live STRATEGY
"""
import contextlib
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import threading

from kept_pages import compares_memory, on_one_processor

START = 1_577_836_800_000
MINUTE = 60_000
MIB = 1 << 20
FLAG = "--memory-limit"
VARIABLE = "PINEFORGE_MEMORY_LIMIT_BYTES"
# The number docs/pages/memory-management.md gives its readers.
# expectation corrected: 437,888 -> 437,664, because the numbers of requests need no store any more.
SMALLEST = 437_664
# What one more bar of history and one more closed trade may add to the peak of
# a start. A bar has 48 bytes. The engine makes its own copy of the history for
# a Pine strategy, so both are there while such a run starts.
BAR = {"native": 64, "pine": 48 + 64}
TRADE = 16
# These columns hold the time of day.
CLOCK = {"events": ["created_at_ms"], "delivery_state": ["oldest_ms"]}
NATIVE = {
    "run": {"session_key": "live-memory", "run_number": 1},
    "clock": {"input_tf": "1", "script_tf": "1", "timezone": "UTC", "session": "24x7",
              "chart_timezone": ""},
    "instrument": {"ticker": "MOCK", "tickerid": "TEST:MOCK", "type": "crypto", "currency": "USD",
                   "basecurrency": "ABC", "description": "", "volumetype": ""},
    "execution": {"initial_capital": 1000000000, "point_value": 1, "account_fx": 1, "price_tick": 0.01,
                  "slippage_ticks": 0, "fee_kind": "CashPerExecution", "fee_value": 6,
                  "quantity_grid": None, "close_execution": "NextEligiblePoint", "max_abs_units": None,
                  "max_open_lots": None, "allowed_open_directions": 3, "initial_margin_fraction": None},
}


def bar(index):
    price = 100 + index % 50
    return START + index * MINUTE, price + .25, price + 1.5, price - 1.75, price + .5, 10


def history(path, bars):
    with path.open("w", encoding="ascii") as file:
        file.write("timestamp,open,high,low,close,volume\n")
        for index in range(bars):
            file.write(",".join(map(str, bar(index))) + "\n")
    return path


def bar_input(index):
    names = ("ts_open", "o", "h", "l", "c", "v")
    return json.dumps({"type": "bar", "bar": dict(zip(names, bar(index)))}) + "\n"


def turns(bars, trades):
    """Closes this many trades, spread over the history."""
    return {"TEST_TRADES": str(trades), "TEST_TRADE_STEP": str(bars // (trades + 1))}


def clean(settings):
    return {**{key: value for key, value in os.environ.items()
               if not key.startswith(("PINEFORGE_", "PF_"))}, **settings}


def peak(pid):
    for line in Path(f"/proc/{pid}/status").read_text().splitlines():
        if line.startswith("VmHWM:"):
            return int(line.split()[1]) * 1024
    raise AssertionError("NOT COMPARED: the system names no peak")


def live(command, inputs, settings):
    """The digest of every line of a run, and the most memory it had used when
    its last input was committed. A report line follows the commit."""
    with tempfile.TemporaryFile() as errors:
        with on_one_processor():
            child = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=errors, env=clean(settings))
        try:
            lines = []
            for text in inputs:
                with contextlib.suppress(BrokenPipeError):
                    child.stdin.write(text.encode())
                    child.stdin.flush()
                line = child.stdout.readline()
                if not line:
                    break
                lines.append(line)
            used = peak(child.pid) if len(lines) == len(inputs) else 0
            with contextlib.suppress(BrokenPipeError):
                child.stdin.close()
            lines.extend(child.stdout)
            code = child.wait()
        finally:
            child.kill()
            child.wait()
        errors.seek(0)
        assert used and code == 0, f"NOT COMPARED: exit {code}: {errors.read().decode()[-4000:]}"
    return [hashlib.sha256(line).hexdigest() for line in lines], used


def rows(ledger):
    """Every table: the number of its rows and their digest, without the time of day."""
    with contextlib.closing(sqlite3.connect(ledger)) as store:
        found = {}
        for (table,) in store.execute(
                "SELECT name FROM sqlite_master WHERE type='table' ORDER BY name").fetchall():
            names = [row[1] for row in store.execute(f"PRAGMA table_info({table})")
                     if row[1] not in CLOCK.get(table, ())]
            digest, count = hashlib.sha256(), 0
            for row in store.execute(f"SELECT {','.join(names)} FROM {table} ORDER BY 1"):
                digest.update(repr(row).encode())
                count += 1
            found[table] = count, digest.hexdigest()
        return found


def counted(ledger):
    """The closed trades and the equity points in the first report. A closed
    trade stands there twice: among all trades and among the closed ones."""
    with contextlib.closing(sqlite3.connect(ledger)) as store:
        (payload,) = store.execute(
            "SELECT CAST(payload AS BLOB) FROM report_snapshots WHERE input_cursor=0").fetchone()
    return payload.count(b'"open_at_end":0') // 2, payload.count(b'"time_ms":')


def command(host, runner, module, work):
    if host == "native":
        config = work / "native.json"
        config.write_text(json.dumps(NATIVE), encoding="ascii")
        market = ["--native-config", config]
    else:
        market = ["--symbol", "TEST:MOCK", "--script-tf", "1",
                  "--syminfo", "mintick=0.01", "--syminfo", "pointvalue=1"]
    return [runner, "run", "--strategy", module, *market, "--mode", "bars", "--feed", "-"]


def first_report(host, base, work):
    """The peak when the first input is committed, for each history. The stores
    of the engine have their smallest size, so they are the same in every run."""
    if host == "native":
        base = [*base, "--native-event-retention", "window"]
    few, many, most = (10_000, 2), (100_000, 2), (300_000, 2)
    hundreds, thousands, all_trades = (100_000, 1_000), (100_000, 10_000), (100_000, 50_000)
    peaks = {}
    for bars, trades in (few, many, most, hundreds, thousands, all_trades):
        with tempfile.TemporaryDirectory(dir=work) as directory:
            ledger = Path(directory) / "ledger.sqlite3"
            _, used = live([*base, "--warmup", history(Path(directory) / "history.csv", bars),
                            "--ledger", ledger, "--report-jsonl=delta", FLAG, str(SMALLEST)],
                           [bar_input(bars)], turns(bars, trades))
            closed, points = counted(ledger)
        print(f"{host}: {bars} bars, {closed} closed trades, {points} equity points: "
              f"peak {used} bytes", flush=True)
        assert closed == trades and points > bars // 2, "NOT COMPARED: another history was asked for"
        peaks[bars, trades] = used

    def added(one, other, what, name):
        each = (peaks[other] - peaks[one]) / (other[what] - one[what])
        print(f"{host}: {each:.1f} bytes a {name} from {one[what]} to {other[what]}", flush=True)
        return each

    added(few, many, 0, "bar")
    added(many, most, 0, "bar")
    added(hundreds, thousands, 1, "closed trade")
    added(thousands, all_trades, 1, "closed trade")
    bar_bytes = added(few, most, 0, "bar")
    trade_bytes = added(hundreds, all_trades, 1, "closed trade")
    if compares_memory(f"a bar adds {bar_bytes:.1f} bytes, allowed below {BAR[host]}, and "
                       f"a closed trade {trade_bytes:.1f}, allowed below {TRADE}"):
        assert bar_bytes < BAR[host] and trade_bytes < TRADE, (
            f"a bar adds {bar_bytes:.1f} bytes, not less than {BAR[host]}, or "
            f"a closed trade adds {trade_bytes:.1f}, not less than {TRADE}")


def limited(host, base, work):
    """A limit for the stores changes the memory and nothing else."""
    bars, trades = 100_000, 10_000
    base = [*base, "--warmup", history(work / "history.csv", bars), "--report-jsonl"]
    found, peaks = {}, {}
    for limit in (None, 64 * MIB, SMALLEST):
        ledger = work / f"{limit}.sqlite3"
        lines, peaks[limit] = live(
            [*base, "--ledger", ledger, *([FLAG, str(limit)] if limit else [])],
            [bar_input(bars + index) for index in range(5)], turns(bars, trades))
        found[limit] = lines, rows(ledger)
        print(f"{host}: limit {limit}: peak {peaks[limit]} bytes", flush=True)
    assert counted(ledger)[0] == trades, "NOT COMPARED: another history was asked for"
    (lines, tables) = found[None]
    for limit in (64 * MIB, SMALLEST):
        assert found[limit][0] == lines, f"{limit}: other report lines"
        other = [name for name in tables if found[limit][1].get(name) != tables[name]]
        assert found[limit][1] == tables, f"{limit}: other rows in {other}"
    if compares_memory(f"peak {peaks[SMALLEST]} bytes with the smallest limit, {peaks[None]} without a limit"):
        assert peaks[SMALLEST] < peaks[None], peaks


def too_small(base, work):
    """A total below the smallest one gives way to it: the run says so, and it is the same run.
    Expectation corrected: refused before it makes a ledger -> it goes on, because
    docs/pages/memory-management.md now says that the programs take the smallest total then."""
    base = [*base, "--warmup", history(work / "history.csv", 10), "--report-jsonl"]
    below, found = str(SMALLEST - 1), {}
    said = (f"pineforge-live: warning: the memory limit of {below} bytes for the engine's stores is below the "
            f"smallest one; they get {SMALLEST} bytes\n")
    for name, options, settings in (("smallest", [FLAG, str(SMALLEST)], {}), ("flag", [FLAG, below], {}),
                                    ("variable", [], {VARIABLE: below})):
        ledger = work / f"{name}.sqlite3"
        result = subprocess.run([*base, "--ledger", ledger, *options], capture_output=True, env=clean(settings),
                                input="".join(bar_input(10 + index) for index in range(3)).encode())
        text = result.stderr.decode()
        assert result.returncode == 0 and text.count(said) == (name != "smallest"), (name, result.returncode, text)
        found[name] = result.stdout, rows(ledger)
    assert found["smallest"][0].count(b"\n") > 3, f"NOT COMPARED: {found['smallest'][0][:2000]!r}"
    assert found["flag"] == found["variable"] == found["smallest"], "another run"


def long_file(base, work):
    """The file of the history can have any size, and none of its text stays in memory. This one has more than the
    512 MiB that were once the most. Its rows have volumes with a million digits, and it comes through a pipe, so it
    takes seconds and no disk."""
    path, ledger, bars = work / "history.csv", work / "ledger.sqlite3", 520
    os.mkfifo(path)

    def write():
        with contextlib.suppress(BrokenPipeError), path.open("w", encoding="ascii") as file:
            file.write("timestamp,open,high,low,close,volume\n")
            for index in range(bars):
                row = ",".join(map(str, bar(index))) + "."
                file.write(row + "0" * (MIB - 1 - len(row)) + "\n")  # 1 MiB with its end

    threading.Thread(target=write, daemon=True).start()
    _, used = live([*base, "--warmup", path, "--ledger", ledger, "--report-jsonl=delta"], [bar_input(bars)], {})
    print(f"a history of {bars} MiB: peak {used} bytes", flush=True)
    assert counted(ledger)[1] > bars // 2, "NOT COMPARED: another history was asked for"
    assert used < 512 * MIB, f"{used} bytes: the run keeps the text of its history"


def run(case, host, runner, module, work):
    base = command(host, runner, module, work)
    if case == "first_report":
        first_report(host, base, work)
    elif case == "limited":
        limited(host, base, work)
    elif case == "refused":
        too_small(base, work)
    elif case == "long_file":
        long_file(base, work)
    else:
        raise ValueError(case)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(*sys.argv[1:3], *map(Path, sys.argv[3:]), Path(directory))
