# SPDX-License-Identifier: Apache-2.0
"""A live run that was stopped goes on from the state beside its ledger.

Run A takes all its inputs in one process. Run B takes the same inputs in several. At the end
both ledgers hold the same rows, both saved states are the same byte for byte, and both
reports are the same.

usage: test_native_live_saved_run.py pineforge-live STRATEGY [CASE]

STRATEGY is the library of native_live_saved_run_strategy.cpp. It can be a converted script of
data/saved_run instead: first.pine for the case first, market.pine for market and limited,
exits.pine for exits, ticks, order_events and ratios, and requests.pine for requests and
requests_killed. TMPDIR, or else the working directory, has to lie on a disk.
"""
import contextlib
import itertools
import json
import os
from pathlib import Path
import random
import re
import shutil
import sqlite3
import struct
import subprocess
import sys
import tempfile
import time

from test_csv_read_memory import piped

HOUR = 3_600_000
START = 1_736_121_600_000  # 6 January 2025, a Monday
WARMUP = 200
# The orders of a case, its mode and its options.
SCRIPTS = {"first": ("", "bars"), "market": ("market", "bars"), "exits": ("exits", "bars"),
           "ticks": ("exits", "ticks"), "order_events": ("exits", "bars", "--order-events"),
           "ratios": ("exits", "bars", "--ratio-interval", "7"),
           "finer": ("market", "bars", "--input-tf", "15"),
           "weekend": ("", "bars", "--input-tf", "60", "--session", "0900-1700"),
           "named_late": ("", "bars", "--input-tf", "60", "--session", "0900-1700"),
           "requests": ("requests", "bars"), "requests_killed": ("requests", "bars"),
           "requests_changed": ("requests", "bars"),
           "warnings": ("", "ticks", "--session", "0900-1700:23456",
                        "--syminfo", "session_corrections=20250113=0900-1230"),
           "unpaid": ("unpaid", "bars"), "noted": ("unpaid", "bars"), "many_open": ("many", "bars")}
NOT_SAVED = "pineforge-live: notice: the state of this run is not saved, "
NOT_USED = "pineforge-live: notice: the saved state is not used, and every input is played again: "


def loaded(inputs, played):
    return (f"pineforge-live: notice: loaded the state saved behind input {inputs} and played "
            f"{played} recorded inputs after it\n")


def history(count):
    """A walk of the price, the same at every start."""
    chance, cents, rows = random.Random(7), 10_000, []
    for index in range(count):
        prices = [cents]
        for _ in range(4):
            cents += chance.randint(-60, 60)
            prices.append(cents)
        opening, high, low, close = (value / 100 for value in
                                     (prices[0], max(prices), min(prices), prices[-1]))
        rows.append({"ts_open": START + index * HOUR, "o": opening, "h": high, "l": low, "c": close,
                     "v": chance.randint(4, 12)})
    return rows


def quarters(bars):
    """The same hours in bars of 15 minutes, from one of the four prices to the next."""
    rows = []
    for bar in bars:
        prices = [bar[name] for name in "ohlcc"]
        for place, (begin, end) in enumerate(zip(prices, prices[1:])):
            rows.append({"ts_open": bar["ts_open"] + place * HOUR // 4, "o": begin, "h": max(begin, end),
                         "l": min(begin, end), "c": end, "v": bar["v"] / 4})
    return rows


def bar_length(bars):
    return min(after["ts_open"] - bar["ts_open"] for bar, after in zip(bars, bars[1:]))


def ticks(bars, length):
    """Four prices of every bar, and the time at which it ends."""
    sequence = 0
    for bar in bars:
        for place, name in enumerate("ohlc"):
            sequence += 1
            yield {"type": "tick", "ts": bar["ts_open"] + place * length // 4, "seq": sequence,
                   "price": bar[name], "qty": bar["v"] / 4}
        yield {"type": "time", "ts": bar["ts_open"] + length}


class Runner:
    """A program and a library over the bars of one chart, the first `warmup` of them its history.
    `orders` is empty for a strategy that sends none, and None where nobody knows."""

    def __init__(self, program, library, work, bars, warmup, mode, options, orders=None):
        self.program, self.library, self.work, self.orders = program, library, work, orders
        self.options, self.history = ["--mode", mode, *options], "warmup.csv"
        (work / "warmup.csv").write_text("timestamp,open,high,low,close,volume\n" + "".join(
            ",".join(str(value) for value in bar.values()) + "\n" for bar in bars[:warmup]))
        self.feed = (list(ticks(bars[warmup:], bar_length(bars))) if mode == "ticks" else
                     [{"type": "bar", "bar": bar} for bar in bars[warmup:]])
        (work / "feed.jsonl").write_text(self.lines(len(self.feed)))
        self.calculations = work / "calculations"
        self.environment = {**os.environ, "TEST_ORDERS": orders or "",
                            "TEST_CALCULATIONS": str(self.calculations)}

    def lines(self, count):
        return "".join(json.dumps(event) + "\n" for event in self.feed[:count])

    def command(self, ledger, *options, library=None, feed="feed.jsonl"):
        return [self.program, "run", "--strategy", library or self.library, "--warmup", self.history,
                "--feed", feed, "--ledger", self.work / ledger, *self.options, *options]

    def run(self, ledger, *options, library=None, feed="feed.jsonl", code=0):
        """What a run says that comes to its end, and how many calculations it made."""
        self.calculations.write_bytes(b"")
        result = subprocess.run(self.command(ledger, *options, library=library, feed=feed), cwd=self.work,
                                env=self.environment, capture_output=True, text=True)
        assert result.returncode == code, (ledger, options, result.returncode, result.stderr)
        return result.stderr, self.calculations.stat().st_size

    def rows(self, ledger):
        with contextlib.closing(sqlite3.connect(self.work / ledger)) as store:
            return {table: store.execute(f"SELECT {columns} FROM {table} ORDER BY 1").fetchall()
                    for table, columns in (("inputs", "input_index, canonical_json, state_hash"),
                                           ("events", "ordinal, input_index, event_id, payload"),
                                           ("report_snapshots", "input_cursor, payload"))}

    def state(self, ledger):
        return (self.work / f"{ledger}.state").read_bytes()

    def put_state(self, ledger, state):
        (self.work / f"{ledger}.state").write_bytes(state)

    def report(self, ledger):
        result = subprocess.run([self.program, "report", "--ledger", self.work / ledger], capture_output=True)
        assert result.returncode == 0, (ledger, result.returncode, result.stderr)
        return result.stdout

    def stops(self, ledger):
        """Three inputs: behind the first and the third the run holds a position, if it ever does,
        and behind the second it holds none. Among ticks the search begins inside a bar."""
        held = ['"open_at_end":1' in payload for _, payload in self.rows(ledger)["report_snapshots"]]
        found = []
        for wanted in (True, False, True) if self.orders else (False, False, False):
            begin = (found[-1] if found else 0) + len(held) // 10 + 2
            stop = next((at for at in range(begin, len(self.feed)) if held[at] == wanted), None)
            assert stop, f"NOT COMPARED: from input {begin} on no place with a position: {wanted}"
            found.append(stop)
        return found


def same_end(runner, ledger, whole="a", saved=True):
    one, other = runner.rows(whole), runner.rows(ledger)
    assert len(one["inputs"]) == len(runner.feed), "NOT COMPARED: a short run"
    assert runner.orders is None or bool(one["events"]) == bool(runner.orders), (
        "NOT COMPARED: orders where none belong, or none")
    for table in one:
        differs = [row[0] for row, its in zip(one[table], other[table]) if row != its]
        assert one[table] == other[table], (ledger, table, len(one[table]), len(other[table]), differs[:5])
    if saved:
        states = runner.state(whole), runner.state(ledger)
        assert states[0] == states[1], (ledger, "another last state", *map(len, states), next(
            (at for at, (a, b) in enumerate(zip(*states)) if a != b), "one is longer"))
    assert runner.report(whole) == runner.report(ledger), (ledger, "another report")


def in_pieces(runner, ledger, stops, options=itertools.repeat(())):
    """One run in several processes, each of which goes on where the last one stopped. Gives the
    first and the last input of each, what it said, and how many calculations it made."""
    begin = 0
    for stop, further in zip((*stops, len(runner.feed)), options):
        yield (begin, stop, *runner.run(ledger, "--max-events", str(stop - begin), *further))
        begin = stop


def goes_on(runner, stops, options=itertools.repeat(()), inputs_in_a_bar=1):
    """Run B stops more than once, so what a loaded run saves is loaded, too. Each of its processes
    has further options."""
    for begin, stop, said, calculations in in_pieces(runner, "b", stops, options):
        print(f"inputs {begin} to {stop}: {calculations} calculations\n{said}", flush=True)
        assert NOT_SAVED not in said and NOT_USED not in said, said
        if begin:
            assert loaded(begin, 0) in said, said
            # One more is the first bar of the history, and another one can have begun ahead of
            # its last input. A converted script doesn't count.
            bars = sum(event["type"] != "tick" for event in runner.feed[begin:stop]) / inputs_in_a_bar
            assert not calculations or abs(calculations - bars) <= min(inputs_in_a_bar, 2), (
                begin, stop, calculations)
    same_end(runner, "b")


def stopped(runner):
    said, _ = runner.run("a")
    assert NOT_SAVED not in said, said
    goes_on(runner, runner.stops("a"))


def ratios(runner):
    """With --ratio-interval the last input of a process gets new ratios. So run A stops where run B
    does, and plays every input again each time."""
    runner.run("whole")
    stops = runner.stops("whole")
    for _, stop, said, _ in in_pieces(runner, "a", stops):
        assert "loaded the state" not in said, said
        if stop < len(runner.feed):
            (runner.work / "a.state").unlink()
    goes_on(runner, stops)


def limited(runner):
    """A run with one limit for the memory of its process goes on from the state of a run without
    one, and the other way round. So does a run that is started again with twice the limit. Under
    a limit, too, a state of no use is passed over, and every input is played again."""
    auto, limit, twice = (("--process-memory-limit", value) for value in ("auto", str(1 << 29), str(1 << 30)))
    runner.run("a", *auto)
    goes_on(runner, (5, *runner.stops("a")), ((), limit, twice, (), auto))
    runner.options += auto
    played_again(runner, "c", runner.state("b")[:-7], ".*saved state")


def started(runner):
    """A run is saved before its first input. The next start goes on from there, and so does a run
    with the same settings and a new ledger."""
    runner.run("a")
    (runner.work / "nothing.jsonl").write_text("")
    runner.run("b", feed="nothing.jsonl")
    runner.put_state("c", runner.state("b"))
    for ledger in ("b", "c"):
        said, calculations = runner.run(ledger)
        assert loaded(0, 0) in said, said
        assert calculations == len(runner.feed) + 1, calculations  # and the first bar of the history
        same_end(runner, ledger)


def quiet(runner):
    """Nothing trades for three bars. Run B stops when it has been told so, and its next process
    takes the bar behind the pause."""
    runner.feed[40:43] = [{"type": "time", "ts": runner.feed[43]["bar"]["ts_open"]}]
    (runner.work / "feed.jsonl").write_text(runner.lines(len(runner.feed)))
    runner.run("a")
    goes_on(runner, (41, 42))


def finer(runner):
    """The chart's bars are put together from quarters of an hour. The history, every process and
    the feed end inside a bar, and the quarters in hand come back with the state."""
    said, _ = runner.run("a")
    assert NOT_SAVED not in said, said
    goes_on(runner, (41, 43, 151), inputs_in_a_bar=4)


def weekend(runner):
    """A chart of weeks from bars of an hour. The hours name no days, so a week is over with Friday's last bar, and the
    Saturday that trades behind it is in none, which the run says. Run B stops between the two, and once more inside
    that Saturday."""
    said, _ = runner.run("a")
    assert NOT_SAVED not in said and "bars_in_no_chart_bar: the hours name no days" in said, said
    saturday = next(place for place, event in enumerate(runner.feed)
                    if time.gmtime(event["bar"]["ts_open"] // 1000).tm_wday == 5)
    goes_on(runner, (saturday, saturday + 3), inputs_in_a_bar=40)


def named_late(runner):
    """A chart of days from bars of an hour. On one day trading ends at noon, and nobody has told run B, which stops at
    the next bar with its state saved. That state looks ahead by the old list. So the start that knows the early close
    passes it over and plays every input again: the last one ends the day now and is recorded anew. Behind it the run
    goes on from its new state, or without any. Its ledger is the one of run A, which knew the day from the start."""
    early = ("--syminfo", "session_corrections=20250213=0900-1200")
    runner.run("a", *early)
    said, _ = runner.run("b", code=1)
    assert "the first missing bar opens at 2025-02-13 12:00" in said and NOT_SAVED not in said, said
    assert runner.state("b"), "NOT COMPARED: no state"
    said, _ = runner.run("b", "--max-events", "2", *early)
    assert said.count(NOT_USED) == 1 and "Inputs recorded anew: 1\n" in said, said
    shutil.copy(runner.work / "b", runner.work / "c")
    for ledger in ("b", "c"):
        said, _ = runner.run(ledger, *early)
        assert NOT_USED not in said and "anew" not in said, said
        assert ("notice: loaded the state" in said) == (ledger == "b"), said
        same_end(runner, ledger)


def first_state(runner, further):
    """Run A is whole. Run B stops behind input 50 and once more `further` inputs later. Gives
    the state of its first stop."""
    runner.run("a")
    runner.run("b", "--max-events", "50")
    state = runner.state("b")
    runner.run("b", "--max-events", str(further))
    return state


def older(runner):
    """The state is much older than the last input, as when no save came through for long. The
    inputs behind it are played, over the whole report that the ledger keeps behind input 1024.
    Behind a newer state nothing needs that report. A start from there does not read it, and so it
    does not find that the report is damaged."""
    old, newest = first_state(runner, 1050), runner.state("b")
    for ledger, state, behind in ("c", old, 50), ("d", newest, 1100):
        shutil.copy(runner.work / "b", runner.work / ledger)
        with contextlib.closing(sqlite3.connect(runner.work / ledger)) as store:
            store.executescript("DROP TRIGGER report_checkpoint_no_update;"
                                "UPDATE report_checkpoints SET payload = payload || ' ' WHERE input_cursor = 1024;")
        runner.put_state(ledger, state)
        said, _ = runner.run(ledger, "--max-events", "1")
        assert loaded(behind, 1100 - behind) in said, said
        assert ("payload_hash_mismatch" in said) == (behind < 1024), (ledger, said)
    runner.put_state("b", old)
    said, _ = runner.run("b")
    assert loaded(50, 1050) in said, said
    same_end(runner, "b")


@contextlib.contextmanager
def under_way(runner, ledger, given):
    """A run that has taken so many inputs and waits for the next one."""
    inputs = 0
    with subprocess.Popen(runner.command(ledger, feed="-"), cwd=runner.work, env=runner.environment,
                          stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE) as child:
        child.stdin.write(runner.lines(given).encode())
        child.stdin.flush()
        while inputs < given:
            assert child.poll() is None, "NOT COMPARED: the run has ended"
            time.sleep(0.01)
            with contextlib.suppress(sqlite3.OperationalError), contextlib.closing(
                    sqlite3.connect(f"file:{runner.work / ledger}?mode=ro", uri=True)) as store:
                inputs, = store.execute("SELECT COUNT(*) FROM inputs").fetchone()
        yield child


def killed(runner):
    """A run that is killed in the middle leaves a ledger and a state with which the next goes on."""
    runner.run("a")
    given = 60
    with under_way(runner, "b", given) as child:
        child.kill()
    said, _ = runner.run("b")
    print(said, flush=True)
    found = re.search(r"loaded the state saved behind input (\d+) and played (\d+) recorded inputs", said)
    assert found and sum(map(int, found.groups())) == given, said
    same_end(runner, "b")


def not_written(runner):
    """A run that can't be saved says so once and before its first input, and goes on like one that
    is saved. In run C the reason is gone after a while, so its clean stop saves it."""
    runner.run("a")
    (runner.work / "b.state.new").mkdir()
    said, _ = runner.run("b")
    assert said.count(NOT_SAVED) == 1 and "b.state.new: Is a directory\n" in said, said
    assert said.index(NOT_SAVED) < said.index("before the first new input the strategy holds"), said
    assert not (runner.work / "b.state").exists()
    same_end(runner, "b", saved=False)
    (runner.work / "c.state.new").mkdir()
    with under_way(runner, "c", 40) as child:
        (runner.work / "c.state.new").rmdir()
        said = child.communicate(runner.lines(len(runner.feed))[len(runner.lines(40)):].encode())[1].decode()
    assert child.returncode == 0 and said.count(NOT_SAVED) == 1, (child.returncode, said)
    same_end(runner, "c")


def played_again(runner, ledger, state, reason, *options):
    """This state is refused for this reason, and the run plays every input again. With other
    options than run A it saves another state."""
    shutil.copy(runner.work / "b", runner.work / ledger)
    runner.put_state(ledger, state)
    said, calculations = runner.run(ledger, *options)
    print(f"{ledger}: {calculations} calculations\n{said}", flush=True)
    assert said.count(NOT_USED) == 1 and re.search(re.escape(NOT_USED) + reason, said), (reason, said)
    assert calculations >= WARMUP + len(runner.feed), (ledger, calculations)
    same_end(runner, ledger, saved=not options)


def damaged(runner):
    """A file that was cut off, that is too long, or in which one byte was turned round."""
    good = first_state(runner, 5)
    places = [len(good) * eighth // 8 + 3 for eighth in range(8)]
    states = [good[:-7], good[:20], b"", good + b"\0", b"no state",
              *(good[:at] + bytes([good[at] ^ 0xFF]) + good[at + 1:] for at in places)]
    for index, state in enumerate(states):
        played_again(runner, f"damaged{index}", state, ".*saved state")


def check_number(data, begin):
    """That of include/pineforge/save/value.hpp."""
    value, whole = 14695981039346656037, len(data) // 8 * 8
    words = (data[at:at + 8] for at in (*range(0, whole, 8), whole))
    for word in (begin, len(data), *(int.from_bytes(some, "little") for some in words)):
        value = (value ^ word) * 1099511628211 % 2**64
        value ^= value >> 32
    return value


def with_another_number(state, old, new):
    """The saved state as somebody leaves it who changes a number in it and puts the check numbers
    right. Its blocks are those of include/pineforge/save/file.hpp."""
    old, new = struct.pack("<d", old), struct.pack("<d", new)
    at, blocks = len(b"PineForge saved state\n") + 12, 0
    changed = state[:at]
    while at < len(state):
        word = int.from_bytes(state[at:at + 4], "little")
        block = state[at + 4:at + 4 + (word & 0x7FFFFFFF)].replace(old, new)
        changed += state[at:at + 4] + block + check_number(block, blocks << 32 | word).to_bytes(8, "little")
        at, blocks = at + 4 + len(block) + 8, blocks + 1
    return changed


def requests_changed(runner):
    """Each request that the script makes while it runs keeps this number, and in the saved state
    it is another one. Its check numbers fit, but the loaded run has another state number."""
    number = 271828.1828
    good = first_state(runner, 5)
    assert good.count(struct.pack("<d", number)) == 3 and with_another_number(good, number, number) == good, (
        "NOT COMPARED: the state isn't laid out as this test reads it")
    played_again(runner, "c", with_another_number(good, number, number + 1),
                 "the loaded run has another state number than the saved one\n")


def foreign(runner):
    """A state of another library, of other settings or of a later input is not used."""
    first_state(runner, 5)
    library = runner.work / "strategy.so"
    library.write_bytes(Path(runner.library).read_bytes() + b"\0")
    runner.run("build", "--max-events", "50", library=library)
    runner.run("settings", "--max-events", "50", "--name", "other")
    played_again(runner, "c", runner.state("build"), "the saved state belongs to another build of the script\n")
    played_again(runner, "d", runner.state("settings"), "the saved state belongs to a run with other settings\n")
    played_again(runner, "e", runner.state("a"), "the ledger does not hold this state behind input 100\n")


def listed(runner):
    """The list of days off gets one more day between two starts. The ledger takes the run, but its
    state looks ahead by the old list, so it is not used."""
    good = first_state(runner, 5)
    played_again(runner, "c", good, "the run has other settings or other listed days than when it was saved\n",
                 "--syminfo", "session_holidays=20250131")


def changed(runner):
    """With a script that was compiled anew, or with another setting, the ledger refuses the start,
    as it does without a state. Then nothing is played again, and nothing says so. With the old
    script and the old settings the run goes on from its state."""
    first_state(runner, 5)
    library = runner.work / "strategy.so"
    library.write_bytes(Path(runner.library).read_bytes() + b"\0")
    for options, other in (((), library), (("--name", "other"), None)):
        said, _ = runner.run("b", *options, library=other, code=1)
        print(said, flush=True)
        assert "native ledger deployment identity or schema mismatch" in said, said
        assert NOT_USED not in said, said
    said, _ = runner.run("b")
    assert loaded(55, 0) in said, said
    same_end(runner, "b")


def forgotten(runner):
    """A strategy that forgets a member when it is loaded. The recorded inputs behind the state
    show it: another order comes than the one in the ledger."""
    good = first_state(runner, 40)
    runner.environment["TEST_FORGETS"] = "1"
    played_again(runner, "c", good, "native replay ")


def history_from_a_pipe(runner):
    """A start that finds the saved state of no use begins again, and nobody can read a pipe twice. Under a
    limit for the memory of the process the history is in a file by then, so the second try has it from there."""
    runner.options += ("--process-memory-limit", "auto")
    good = first_state(runner, 5)
    with piped(runner.work / "warmup.csv") as pipe:
        runner.history = pipe.name
        played_again(runner, "c", good[:-7], ".*saved state")


def warnings(runner):
    """Each warning of the engine stands on the screen once: one that the run begins with ahead of its
    first new input, and one that an input brings behind that input. A new start says both at once, from
    the saved state and without it."""
    noon, tuesday = START + (7 * 24 + 12) * HOUR, START + (8 * 24 + 9) * HOUR
    feed = [event for event in runner.feed if not noon + HOUR <= event["ts"] < tuesday]
    for number, trade in enumerate((event for event in feed if event["type"] == "tick"), 1):
        trade["seq"] = number
    third = next(place for place, event in enumerate(feed) if event["ts"] == noon + HOUR // 2)
    # The hours of that Monday end at half past twelve, and two trades come behind.
    feed[third]["ts"] = noon + 40 * HOUR // 60
    feed.insert(third, {"type": "time", "ts": noon + 35 * HOUR // 60})
    runner.feed = feed
    (runner.work / "feed.jsonl").write_text(runner.lines(len(feed)))
    begins = "pineforge-live: warning: "
    facts = begins + ("symbol_facts_by_default: give them in the --syminfo file, or before the run with the "
                      "strategy_set_syminfo functions (currency: USD, mintick: 0.01, pointvalue: 1, timezone: UTC)")
    # expectation corrected: "the end of the hours that session_corrections gives this date" -> "the close that
    # session_corrections or the list of all trading days gives this date", because "that is so behind the hours that
    # `session_corrections` gives a date, and behind the close that the list of all trading days gives it"
    # (docs/pages/report-schema.md).
    late = begins + ("bars_in_no_chart_bar: its chart bar had been calculated at the close that session_corrections "
                     "or the list of all trading days gives this date, so it is in none; a run over history has it in "
                     "that bar; if it is the closing print, announce such prints before the run with closing_prints "
                     "(first_day: 2025-01-13, first_time: 12:40)")

    def told(ledger, *options):
        said, _ = runner.run(ledger, *options)
        ahead, _, behind = said.partition("before the first new input the strategy holds")
        # Two lines more are the program's own: the library of this test is written by hand and tells it less.
        return [[line for line in text.splitlines()
                 if line.startswith(begins) and " compiled strategy lacks " not in line] for text in (ahead, behind)]

    for start in ("the first one", "one from the saved state", "one without it"):
        if start == "one without it":
            (runner.work / "a.state").unlink()
        said, wanted = told("a"), [[facts], [late]] if start == "the first one" else [[late, facts], []]
        assert said == wanted, (start, said)
    given = [word for fact in ("currency=USD", "mintick=0.01", "pointvalue=1") for word in ("--syminfo", fact)]
    said = told("b", "--timezone", "UTC", *given, "--max-events", "1")
    assert said == [[], []], said


def unpaid(runner):
    """Every bar asks for an entry that the account can't pay. The engine counts them all, and the screen says it once,
    with the number behind the history. A new start says it once with the number by then, and both runs end alike."""
    def counts(said):
        return [re.search(r"entries: (\d+)", line)[1] for line in said.splitlines()
                if line.startswith("pineforge-live: warning: entries_not_paid_for: ")]

    runner.orders = None  # nothing trades here
    said, _ = runner.run("a")
    assert counts(said) == [str(WARMUP)], said
    in_parts = [counts(said) for _, _, said, _ in in_pieces(runner, "b", (10, 50))]
    assert in_parts == [[str(WARMUP + begin)] for begin in (0, 10, 50)], in_parts
    same_end(runner, "b")


def noted(runner):
    """The ledger keeps what the run has warned of, and `status` shows it: each warning once, with its count as it
    stands. So it is behind a first start, behind one from the saved state and behind one without it. A start from the
    saved state doesn't read the inputs in front of that again, so it takes over an entry that it doesn't meet itself,
    and says it. One without it plays every input again, and what it doesn't meet then is true no more. A run that
    warns of nothing shows no such list."""
    def kept(ledger):
        result = subprocess.run([runner.program, "status", "--ledger", runner.work / ledger], capture_output=True,
                                text=True)
        assert result.returncode == 0, (ledger, result.returncode, result.stderr)
        return json.loads(result.stdout).get("warnings")

    earlier = {"args": {"count": 2, "hint": "of an earlier start"}, "code": "met_before"}
    line = "pineforge-live: warning: met_before: of an earlier start (count: 2)\n"
    taken = 0
    for more, start in ((10, "the first one"), (40, "one from the saved state"), (50, "one without it")):
        from_state = start == "one from the saved state"
        if from_state:
            with contextlib.closing(sqlite3.connect(runner.work / "a")) as store, store:
                store.execute("UPDATE metadata SET run_warnings=?", (json.dumps([*kept("a"), earlier]),))
        elif start == "one without it":
            (runner.work / "a.state").unlink()
        said, _ = runner.run("a", "--max-events", str(more))
        taken += more
        entries = kept("a")
        assert entries, (start, "the status shows no warnings")
        assert (earlier in entries, line in said) == (from_state, from_state), (start, entries, said)
        on_screen = re.findall("^pineforge-live: warning: ([a-z_]+): ", said, re.MULTILINE)
        assert sorted(entry["code"] for entry in entries) == sorted(on_screen), (start, entries, said)
        # Every bar asks for an entry that the account can't pay.
        counts = [entry["args"]["entries"] for entry in entries if entry["code"] == "entries_not_paid_for"]
        assert counts == [WARMUP + taken], (start, counts)
    runner.environment["TEST_ORDERS"] = ""
    given = [word for fact in ("currency=USD", "mintick=0.01", "pointvalue=1") for word in ("--syminfo", fact)]
    runner.run("b", "--session", "24x7", "--timezone", "UTC", *given, "--max-events", "1")
    assert kept("b") is None, kept("b")


def many_open(runner):
    """Each bar asks for 25 entries, and nothing closes them. The ledger's row of an input names every open position, so
    it is longer than 1 MiB here. The report has them all, and a run without its saved state starts again."""
    runner.run("a")
    shortest = min(len(payload) for cursor, payload in runner.rows("a")["report_snapshots"] if cursor)
    assert shortest > 1 << 20, f"NOT COMPARED: a row of {shortest} bytes"
    # The entries of a bar fill at the next open, so those of the last bar still wait.
    filled = 25 * (WARMUP + len(runner.feed) - 1)
    assert runner.report("a").count(b'"open_at_end":1') == filled
    runner.run("b", "--max-events", "6")
    (runner.work / "b.state").unlink()
    said, calculations = runner.run("b")
    assert "loaded the state" not in said and calculations >= WARMUP + len(runner.feed), (calculations, said)
    same_end(runner, "b")


CASES = {**dict.fromkeys(SCRIPTS, stopped), "ratios": ratios, "limited": limited, "started": started,
         "quiet": quiet, "finer": finer, "weekend": weekend, "named_late": named_late, "older": older,
         "killed": killed, "not_written": not_written, "damaged": damaged, "foreign": foreign, "listed": listed,
         "changed": changed, "forgotten": forgotten, "pipe": history_from_a_pipe,
         "requests_killed": killed, "requests_changed": requests_changed, "warnings": warnings,
         "unpaid": unpaid, "noted": noted, "many_open": many_open}


def main(program, library, case="first"):
    orders, mode, *options = SCRIPTS.get(case, SCRIPTS["market"])
    longer_chart = {"weekend": "W", "named_late": "D"}.get(case)
    live_bars = 1144 if longer_chart else {"older": 1200, "many_open": 10}.get(case, 100)
    bars, warmup = history(WARMUP + live_bars), WARMUP
    if case == "finer":
        bars, warmup = quarters(bars)[:-1], 4 * WARMUP + 2
    elif case == "warnings" or longer_chart:
        # Eight hours of each weekday. The feed begins with the second Monday, or with the fifth one. Then its first
        # week has a Saturday as well, or the Thursday of its second one ends at noon.
        times = ((bar, time.gmtime(bar["ts_open"] // 1000)) for bar in bars)
        bars, warmup = [bar for bar, at in times if 9 <= at.tm_hour < 17 and (
            at.tm_wday < 5 or (case == "weekend" and (at.tm_mon, at.tm_mday) == (2, 8))) and not (
            case == "named_late" and (at.tm_mon, at.tm_mday) == (2, 13) and at.tm_hour >= 12)], 40
        warmup *= 4 if longer_chart else 1
    with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR", Path.cwd())) as folder:
        CASES[case](Runner(os.path.abspath(program), os.path.abspath(library), Path(folder), bars, warmup, mode,
                           ["--symbol", "TEST:SAVED", "--script-tf", longer_chart or "60", *options], orders))
    print(f"PASS {case}", flush=True)


if __name__ == "__main__":
    main(*sys.argv[1:])
