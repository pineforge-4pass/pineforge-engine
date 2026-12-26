# SPDX-License-Identifier: Apache-2.0
"""Rows of a price file that stand out.

Some price files write a time without a trade as a row of noughts, and a run would trade at that price. So a price of 0
is refused in a chart and in the exchange's own days, unless the facts of the market say trades_at_zero or the file has
a price below 0, too. A low above the high is refused in every file. An open or a close can lie outside of the high and
the low in real files. A chart with such a bar is refused, because nobody knows how an order fills in it. What a run
takes all the same is named once for each file, in the report and on the screen. All programs say it in the same words.
The prices are made up.

usage: test_odd_rows.py batch <pineforge-run-test> <strategy library>
       test_odd_rows.py live <pineforge-live> <strategy library>
"""
import json
from pathlib import Path
import random
import subprocess
import sys
import tempfile

from test_open_quote import CLEAN, KEY, MINUTE, ROOT, START, pf_bars, refusal, run_strategy

DAY = 1440 * MINUTE
NAMES = "timestamp,open,high,low,close,volume"
LEAVE_OUT = ("If nothing traded then, leave the row out; if this market really trades at 0, say `trades_at_zero`: true "
             "in its facts")
NO_PRICE = f" has a price of 0. {LEAVE_OUT}"
WIDEN = (". TradingView's own data has such rows: widen high and low so that they hold open and close, or take the row "
         "out")
NOUGHTS = (0, 0, 0, 0)
BELOW, ABOVE = "the close 100.5 lies below the low 101.0", "the open 105.25 lies above the high 105.0"


def file(changed=(), width=MINUTE, count=8, names=NAMES):
    """So many bars, one after the other. Bar k stands on line k + 2. `changed` has other prices by their bars."""
    changed, unit = dict(changed), 1 if names.startswith("timestamp") else 1000
    return names + "\n" + "".join(",".join(map(str, (
        (START + k * width) // unit, *changed.get(k, (100 + k, 102 + k, 98 + k, 101 + k)), 5))) + "\n"
        for k in range(count))


def at_zero(rows):
    return lambda name, place: (
        f"{name}: {rows} a price of 0, the first on {place}, and the run takes it for a price. {LEAVE_OUT}.")


def outside(which, rows="1 row"):
    return lambda name, place: (
        f"{name}: in {rows} of its file the open or the close lies outside of the high and the low, first on {place}: "
        f"{which}. The run takes these prices as they are.")


ONE = [at_zero("1 row of its file has")]
# The prices of some bars, the facts of the market, and the answer to such a file as a chart, as the exchange's own days
# and as another symbol's days: the refusal behind the place of bar 3, or what the report notes.
SCENES = {
    "a row of noughts": ({3: NOUGHTS}, None, NO_PRICE, NO_PRICE, ONE),
    "two rows of noughts": (
        {3: NOUGHTS, 5: NOUGHTS}, None, NO_PRICE, NO_PRICE, [at_zero("2 rows of its file have")]),
    "a close of 0 alone": (
        {3: (103, 105, 101, 0)}, None, NO_PRICE, NO_PRICE,
        [*ONE, outside("the close 0.0 lies below the low 101.0")]),
    "noughts in a market that trades at 0": ({3: NOUGHTS}, {"trades_at_zero": True}, [], [], []),
    "noughts, and the table of its facts says so": (
        {3: NOUGHTS}, {"syminfo_metadata": {"trades_at_zero": "yes"}}, [], [], []),
    "noughts in a market that doesn't trade there": (
        {3: NOUGHTS}, {"trades_at_zero": False}, NO_PRICE, NO_PRICE, ONE),
    "noughts beside a price below 0": ({3: NOUGHTS, 5: (-1, 1, -2, 0.5)}, None, [], [], []),
    "a low above the high": ({3: (103, 102, 104, 103)}, None, *[": the low 104.0 lies above the high 102.0"] * 3),
    "a high of 0 alone": (
        {3: (103, 0, 101, 104)}, None, NO_PRICE, NO_PRICE, ": the low 101.0 lies above the high 0.0"),
    "a close below the low": (
        {3: (103, 105, 101, 100.5)}, None, f": {BELOW}{WIDEN}", [outside(BELOW)], [outside(BELOW)]),
    "an open above the high, twice": (
        {3: (105.25, 105, 101, 104), 4: (107, 106, 102, 105)}, None, f": {ABOVE}{WIDEN}",
        [outside(ABOVE, "2 rows")], [outside(ABOVE, "2 rows")]),
    "prices in order": ({}, None, [], [], []),
}
ALSO_BINARY = "a row of noughts", "a low above the high", "a close below the low"
# The same chart with a row of noughts in other forms, and the line of that row.
FORMS = {
    "blank lines": (file({3: NOUGHTS}).replace("\n", "\n\n", 3), 8),
    "lines that end with two characters": (file({3: NOUGHTS}).replace("\n", "\r\n"), 5),
    "a byte order mark in front of the names": ("\ufeff" + file({3: NOUGHTS}), 5),
    "TradingView's file": (file({3: NOUGHTS}, names="time,open,high,low,close,Volume"), 5),
}


def answer(program, module, work, whose, path, facts):
    """What a program says of a run with this file: a refusal, or what the report notes. The screen has the notes, too,
    and names nothing in the facts as without an effect; if it says anything else, its lines stand beside the notes."""
    index, record = work / "index.json", work / "facts.json"
    command = [*program, "--so", module, "--input-tf", "1", "--script-tf", "1", "--spill-dir", work]
    if whose == "chart":
        command += ["--ohlcv-bin" if path.suffix == ".bin" else "--ohlcv", path]
    else:
        days = {"1D": str(path)}
        index.write_text(json.dumps({"symbols": {}, "own_feeds": days} if whose == "own" else {
            "symbols": {KEY: {"feeds": days, "syminfo": facts or {}}}}), encoding="utf-8")
        command += ["--ohlcv", work / "chart.csv", "--symbol-feeds", index]
    if facts and whose != "other":
        record.write_text(json.dumps(facts), encoding="utf-8")
        command += ["--syminfo", record]
    result = subprocess.run(list(map(str, command)), capture_output=True, env=CLEAN)
    if result.returncode:
        assert result.returncode == 1, result
        return refusal(result.stdout)
    notes = json.loads(result.stdout)["diagnostics"].get("notes", [])
    screen = [line for line in result.stderr.decode().splitlines() if "of its file" in line or "set nothing" in line]
    return notes if screen == [f"warning: {note}" for note in notes] else (notes, screen)


def by_run_strategy(module, path, facts=None, **bounds):
    """The same of scripts/run_strategy.py, which has no notes."""
    try:
        _, options = run_strategy.inputs_run_kwargs(
            {"runtime_overrides": facts or {}, "input_tf": "1", "script_tf": "1", **bounds}, path.parent, path, env={})
        run_strategy.Strategy(module).run(path, **options)
    except (ValueError, RuntimeError) as error:
        return str(error)
    return []


def batch(runner, module, work):
    programs = {"pineforge-run": [runner], "run_json.py": [sys.executable, "-B", ROOT / "docker" / "run_json.py"]}
    path, wrong = work / "prices.csv", []
    (work / "chart.csv").write_text(file(), encoding="utf-8")

    def check(name, got, expected):
        if got != expected:
            wrong.append(f"{name}: {got}")

    def ask(name, whose, prices, facts, place, expected):
        """Both programs have to say this of the file."""
        label = {"chart": "", "own": "own_feeds 1D", "other": f"{KEY} 1D"}[whose]
        code = (("chart_bars_unreadable", "value") if whose == "chart"
                else ("symbol_feeds_refused", "feed_value_invalid"))
        for program, command in programs.items():
            front = (f"binary bars: {prices}" if prices.suffix == ".bin" else f"--ohlcv: {prices}" if whose == "chart"
                     else f"--symbol-feeds: {prices}" if program == "pineforge-run"
                     else f"--symbol-feeds: feed {label.replace(' ', '@')} ({prices})")
            check(f"{name}, {whose}, {prices.suffix}, {program}", answer(command, module, work, whose, prices, facts),
                  (f"{front} {place}{expected}", *code) if isinstance(expected, str)
                  else [note(label, place) for note in expected])

    for name, (changed, facts, *answers) in SCENES.items():
        for whose, expected in zip(("chart", "own", "other"), answers):
            width, time = (MINUTE, "2024-01-01 00:03 UTC") if whose == "chart" else (DAY, "2024-01-04 00:00 UTC")
            path.write_text(file(changed, width), encoding="utf-8")
            ask(name, whose, path, facts, f"line 5 ({time})", expected)
            if name in ALSO_BINARY:
                binary = work / f"{whose}.bin"
                pf_bars.convert_csv(path, binary, symbol=KEY, tf="1" if whose == "chart" else "1D",
                                    feed=whose != "chart")
                ask(name, whose, binary, facts, f"bar 4 ({time})", expected)
        path.write_text(file(changed), encoding="utf-8")
        expected = answers[0] and f"OHLCV CSV {path} line 5 (2024-01-01 00:03 UTC){answers[0]}"
        check(f"{name}, run_strategy.py", by_run_strategy(module, path, facts), expected)
        check(f"{name}, run_strategy.py, from the third bar on",
              by_run_strategy(module, path, facts, ohlcv_start_ms=START + 2 * MINUTE), expected)
    late = {4096: NOUGHTS}, 4098, "2024-01-03 20:16"  # behind the first 4,096 rows, which are looked at together
    for name, text, line, time in (
            *((form, text, line, "2024-01-01 00:03") for form, (text, line) in FORMS.items()),
            ("a long file", file(late[0], count=9000), *late[1:])):
        path.write_bytes(text.encode())
        ask(name, "chart", path, None, f"line {line} ({time} UTC)", NO_PRICE)
        check(f"{name}, run_strategy.py", by_run_strategy(module, path),
              f"OHLCV CSV {path} line {line} ({time} UTC){NO_PRICE}")
    path.write_text(file(), encoding="utf-8")
    word = 'syminfo.trades_at_zero must be true or false, got "often"'
    for program, command in programs.items():
        check(f"another word, {program}", answer(command, module, work, "other", path, {"trades_at_zero": "often"}), (
            f"--symbol-feeds: {KEY}: {word}", "syminfo_unreadable", "value_type"))
    check("another word, run_strategy.py", by_run_strategy(module, path, {"trades_at_zero": "often"}),
          f"runtime_overrides: {word}")
    assert not wrong, "\n".join(["", *wrong])


def as_a_plain_look():
    """pf_bars.OddRows compares whole columns first. It finds what a look at each row finds."""
    dice = random.Random(20261226)
    some = [0.5, 1, 1.5, 2, 1e-300, 1e300, 0.1, 0.30000000000000004, 0.3]
    for _ in range(120):
        rare, rows = dice.choice((0, 0.001, 0.05)), []
        for _ in range(dice.choice((1, 2, 60, 4095, 4096, 4097, 5000)) if rare else 40):
            low, *between, high = sorted(dice.choices(some, k=4))
            prices = [between[0], high, low, between[1]]
            if dice.random() < rare:
                prices[dice.randrange(4)] = dice.choice((0, -0.0, -1, 3, *some))
            rows.append(prices)
        odd = pf_bars.OddRows(b"".join(pf_bars.BAR_RECORD.pack(*prices, 5, START + k * MINUTE)
                                       for k, prices in enumerate(rows)))
        for kind, places in {
                "zero": [k for k, prices in enumerate(rows) if 0 in prices],
                "crossed": [k for k, (_, high, low, _) in enumerate(rows) if low > high],
                "outside": [k for k, (opened, high, low, close) in enumerate(rows) if low <= high and not (
                    low <= opened <= high and low <= close <= high)]}.items():
            first = places and (len(places), places[0], tuple(rows[places[0]]), START + places[0] * MINUTE)
            assert getattr(odd, kind) == (first or None), (kind, getattr(odd, kind), first)
        assert odd.below_zero == any(min(prices) < 0 for prices in rows)


def live(runner, strategy, work):
    """The refusal of a live run's history names the line. test_native_live_price_of_zero.py has its prices of 0."""
    path, feed, ledger = work / "history.csv", work / "feed.jsonl", work / "ledger.sqlite3"
    feed.write_text("", encoding="utf-8")
    for name in ("a low above the high", "a close below the low"):
        changed, _, words, *_ = SCENES[name]
        path.write_text(file(changed), encoding="utf-8")
        result = subprocess.run([
            runner, "run", "--strategy", strategy, "--warmup", path, "--mode", "bars", "--ledger", ledger,
            "--webhook-url", "http://127.0.0.1:1/unused", "--allow-insecure-http", "--feed", feed,
            "--script-tf", "1", "--symbol", "TEST:MADE"], capture_output=True, text=True, env=CLEAN)
        assert result.returncode == 1 and not ledger.exists(), (name, result)
        assert result.stderr.splitlines()[-1] == f"pineforge-live: warmup line 5 (2024-01-01 00:03 UTC){words}", (
            name, result.stderr)


if __name__ == "__main__":
    case, program, library = sys.argv[1], *(Path(name).resolve() for name in sys.argv[2:])
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        {"batch": batch, "live": live}[case](program, library, Path(directory))
    if case == "batch":
        as_a_plain_look()
    print(f"PASS test_odd_rows {case}")
