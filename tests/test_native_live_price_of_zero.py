# SPDX-License-Identifier: Apache-2.0
"""A price at or below 0 in a live feed is none. 1.16.0 refused it, and 2.0.0 took it: keep it out.

Some feeds write a time in which nothing traded as a bar of noughts, as a trade at 0, or with -1. pineforge-live of
1.16.0 ended at the first one. 2.0.0 and 2.0.2 took it for a price: a stop at 95 filled at 0, and that order went out to
the receiver. Now the run takes it like a `time` event and goes on. Where the user says trades_at_zero, or the history
that the run starts with has a price below 0, such a price is one like any other.

usage: test_native_live_price_of_zero.py pineforge-live STRATEGY PROGRAM

STRATEGY is the library of native_live_price_of_zero_strategy.cpp: long above 100, with a stop at 95. PROGRAM sits
straight on the engine (native_live_replay_native_strategy.cpp). All prices are made up.
"""
import contextlib
import itertools
import json
from pathlib import Path
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile

MINUTE = 60_000
START = 1_704_067_200_000  # 1 January 2024, a Monday
# Open, high, low and close. RISE closes above 100, so an entry fills at the open of the bar behind it.
UNDER, RISE, FILL = (99, 99.5, 98.5, 99), (99, 101.5, 98.5, 101), (101, 102, 100.5, 101.5)
CALM, ZERO, NONE = (101.5, 102, 101, 101.5), (0, 0, 0, 0), (-1, -1, -1, -1)
# Where 0 is a price, the stop at 95 fills at it. CALM closes above 100, so an entry follows on the bar behind that.
BOUGHT, SOLD, AGAIN = ("buy", 1, 101), ("sell", 1, 0), ("buy", 1, 101.5)
HELD = 'the strategy holds long 1 at 101 "Long"'
STAYS = "and the position stays as it is"
SETTINGS = {
    "run": {"session_key": "price-of-zero", "run_number": 1},
    "clock": {"input_tf": "1", "script_tf": "1", "timezone": "UTC", "session": "24x7", "chart_timezone": "UTC"},
    "instrument": {"ticker": "ZERO", "tickerid": "TEST:ZERO", "type": "crypto", "currency": "USDT",
                   "basecurrency": "ETH", "description": "", "volumetype": ""},
    "execution": {"initial_capital": 100000, "point_value": 1, "account_fx": 1, "price_tick": 0.01,
                  "slippage_ticks": 0, "fee_kind": "Percent", "fee_value": 0, "quantity_grid": None,
                  "close_execution": "NextEligiblePoint", "max_abs_units": None, "initial_margin_fraction": None,
                  "max_open_lots": None, "allowed_open_directions": 3}}


def bar(at, prices):
    """The bar that opens at this minute."""
    return {"type": "bar", "bar": {"ts_open": START + at * MINUTE, **dict(zip("ohlc", prices)), "v": 1}}


def quiet(at):
    return {"type": "time", "ts": START + at * MINUTE}


def feed(place):
    """Six minutes, of which `place` is the fourth. The run is long by then."""
    return [bar(3, RISE), bar(4, FILL), bar(5, CALM), place, bar(7, CALM), bar(8, CALM)]


class Live:
    def __init__(self, program, strategy, native, folder):
        self.program, self.strategy, self.native, self.folder = program, strategy, native, Path(folder)
        self.count = itertools.count()

    def run(self, events, *options, chart="1", mode="bars", ledger=None, strategy=None, history=None, code=0):
        """The ledger of a run, and what the run says on the screen."""
        ledger = ledger or self.folder / f"{next(self.count)}.sqlite3"
        history = history or [bar(at, UNDER) for at in range(3)]
        (self.folder / "history.csv").write_text("timestamp,open,high,low,close,volume\n" + "".join(
            ",".join(map(str, event["bar"].values())) + "\n" for event in history))
        (self.folder / "feed.jsonl").write_text("".join(json.dumps(event) + "\n" for event in events))
        done = subprocess.run([
            self.program, "run", "--strategy", strategy or self.strategy, "--warmup", self.folder / "history.csv",
            "--feed", self.folder / "feed.jsonl", "--ledger", ledger, "--mode", mode, "--script-tf", chart,
            "--symbol", "TEST:ZERO", *options], capture_output=True, text=True)
        assert done.returncode == code, (options, done.returncode, done.stderr)
        return ledger, done.stderr

    def chart_bars(self, ledger):
        """On how many bars the strategy has calculated, the history included."""
        done = subprocess.run([self.program, "report", "--ledger", ledger], capture_output=True, text=True, check=True)
        return json.loads(done.stdout)["report"]["script_bars_processed"]

    def kept(self, ledger, code="price_of_zero"):
        """What the ledger's list of warnings holds under this name."""
        done = subprocess.run([self.program, "status", "--ledger", ledger], capture_output=True, text=True, check=True)
        held = [entry["args"] for entry in json.loads(done.stdout).get("warnings", ()) if entry["code"] == code]
        assert len(held) < 2, held
        return held[0] if held else None


def read(ledger, query):
    with contextlib.closing(sqlite3.connect(ledger)) as store:
        return store.execute(query).fetchall()


def inputs(ledger):
    """Each input, and the engine's number for its own state behind it."""
    return read(ledger, "SELECT input_index, canonical_json, state_hash FROM inputs ORDER BY input_index")


def messages(ledger):
    """What goes out to a receiver, and behind which input."""
    return read(ledger, "SELECT input_index, payload FROM events ORDER BY ordinal")


def orders(ledger):
    """The side, the size and the price of each order that goes out."""
    sent = [json.loads(text)["order"] for _, text in messages(ledger)]
    return [(order["action"], order["contracts"], order["price"]) for order in sent]


def states(ledger):
    return [state for _, _, state in inputs(ledger)]


def named(said, code="price_of_zero"):
    return [line for line in said.splitlines() if line.startswith(f"pineforge-live: warning: {code}: ")]


def counts(said):
    return [int(re.search(r"\(count: (\d+), ", line)[1]) for line in named(said)]


def bars(live):
    """Whichever of a bar's four prices is at or below 0: the run goes on as with a `time` event for the end of that
    bar."""
    told, said = live.run(feed(quiet(7)))
    assert orders(told) == [BOUGHT] and not named(said), (orders(told), said)
    for prices in (ZERO, NONE, (0, 102, 0, 101.5), (101.5, 102, 0, 101.5), (101.5, 102, 0, 0), (0, 102, 101, 101.5),
                   (101.5, 102, -1, 101.5), (101.5, 102, 101, -1)):
        ledger, said = live.run(feed(bar(6, prices)))
        assert orders(ledger) == [BOUGHT], (prices, orders(ledger))
        assert states(ledger) == states(told), prices
        line, = named(said)
        assert STAYS in line and "--syminfo trades_at_zero=true" in line and line.endswith(
            "(count: 1, first_day: 2024-01-01, first_time: 00:06, last_day: 2024-01-01, last_time: 00:06, "
            "timezone: UTC)"), line


def trades(live):
    """A trade at or below 0 is a `time` event of its moment. It keeps its number, and the trades behind it go on from
    there. A trade of size 0 is one: some programs write 0 where they know no size."""
    def single(place, size=1):
        number = itertools.count(1)
        for event in feed(place):
            if event["type"] == "time":
                yield event
                continue
            prices = [event["bar"][name] for name in "ohlc"]
            for quarter, price in enumerate(prices if min(prices) > 0 else prices[:1]):
                yield {"type": "tick", "ts": event["bar"]["ts_open"] + quarter * MINUTE // 4, "seq": next(number),
                       "price": price, "qty": size}

    for place, size, count in (quiet(6), 1, []), (quiet(6), 0, []), (bar(6, ZERO), 1, [1]), (bar(6, NONE), 0, [1]):
        ledger, said = live.run(single(place, size), mode="ticks")
        assert orders(ledger) == [BOUGHT] and counts(said) == count, (place, size, orders(ledger), said)


def with_and_without_a_position(live):
    """The screen names the first one, the first one that meets an open position, and at the end their number."""
    ledger, said = live.run([bar(3, ZERO), bar(4, RISE), bar(5, FILL), bar(6, ZERO), bar(7, ZERO), bar(8, CALM)])
    assert orders(ledger) == [BOUGHT] and counts(said) == [1, 2, 3], (orders(ledger), said)
    assert [STAYS in line for line in named(said)] == [False, True, False], said
    held = live.kept(ledger)
    assert held and STAYS in held.pop("hint") and held == {
        "count": 3, "first_day": "2024-01-01", "first_time": "00:03", "last_day": "2024-01-01", "last_time": "00:07",
        "timezone": "UTC"}, held


def in_the_history(live):
    """The same rows as history, up to a nought as well as past it: the run holds the position that it would have behind
    the same feed, and behind a nought at the end the first bar of the feed follows."""
    events = [*(bar(at, UNDER) for at in range(3)), *feed(bar(6, ZERO)), bar(9, (101.5, 102, 101, 0)), bar(10, ZERO),
              bar(11, CALM), bar(12, CALM)]
    for length, count in (7, [1, 2, 3]), (9, [1, 2, 3]), (11, [3]):
        ledger, said = live.run(events[length:], history=events[:length])
        assert HELD in said and orders(ledger) == [] and counts(said) == count, (length, said)
        before = inputs(ledger)
        for state in True, False:
            if not state:
                Path(f"{ledger}.state").unlink()
            _, said = live.run(events[length:], history=events[:length], ledger=ledger)
            assert ("loaded the state" in said) == state and counts(said) == [3], (length, said)
            assert HELD in said and inputs(ledger) == before, (length, said)
    _, said = live.run([bar(9, CALM)], "--syminfo", "trades_at_zero=true", history=events[:9])
    assert 'the strategy holds long 1 at 101.5 "Long"' in said and not named(said), said
    night = [bar(at, UNDER) for at in range(10)] + [bar(at, ZERO) for at in (10, 700, 1439)]
    ledger, said = live.run([bar(1440, RISE), bar(1441, FILL)], "--session", "0000-0010", history=night)
    assert orders(ledger) == [BOUGHT] and counts(said) == [3], (orders(ledger), said)
    _, said = live.run([bar(3, CALM)], history=[bar(at, ZERO) for at in range(3)], code=1)
    assert "the warmup has a price at or below 0 in each row, so it holds no bar" in said, said
    (live.folder / "settings.json").write_text(json.dumps(SETTINGS))
    _, said = live.run(events[9:], "--native-config", live.folder / "settings.json", strategy=live.native,
                       history=events[:9], code=1)
    assert not named(said), said


def the_history_decides(live):
    """With a price below 0 in its history the market trades there, and the start says so once. The user's word goes
    before it. The feed decides nothing: there a price below 0 is none either."""
    before = [bar(0, (1, 2, -1, 1)), bar(1, UNDER), bar(2, UNDER)]
    ledger, said = live.run(feed(bar(6, ZERO)), history=before)
    assert orders(ledger) == [BOUGHT, SOLD, AGAIN] and not named(said), (orders(ledger), said)
    line, = named(said, "prices_below_zero")
    assert "--syminfo trades_at_zero=false" in line and line.endswith(
        "(count: 1, first_day: 2024-01-01, first_time: 00:00, timezone: UTC)"), line
    held = live.kept(ledger, "prices_below_zero")
    assert held and held["count"] == 1 and held["hint"] in line and not live.kept(ledger), held
    ledger, said = live.run(feed(bar(6, ZERO)), "--syminfo", "trades_at_zero=false", history=before)
    assert orders(ledger) == [BOUGHT] and counts(said) == [1, 2], (orders(ledger), said)
    assert not named(said, "prices_below_zero") and not live.kept(ledger, "prices_below_zero"), said
    ledger, said = live.run([*feed(bar(6, (101.5, 102, -1, 101.5))), bar(9, ZERO), bar(10, CALM), bar(11, CALM)])
    assert orders(ledger) == [BOUGHT] and counts(said) == [1, 2], (orders(ledger), said)


def by_the_users_word(live):
    """trades_at_zero, on the line or in the file with the facts of the market."""
    facts = live.folder / "facts.json"
    price, none = [BOUGHT, SOLD, AGAIN], [BOUGHT]
    for text, word, sent in (("true", "true", price), ("1", "1", price), ('"yes"', "yes", price),
                             ("false", "false", none), ('"no"', "no", none)):
        facts.write_text(json.dumps({"syminfo": {"trades_at_zero": json.loads(text)}}))
        for option in f"trades_at_zero={word}", facts:
            ledger, said = live.run(feed(bar(6, ZERO)), "--syminfo", option)
            assert orders(ledger) == sent and bool(named(said)) == (sent == none), (option, orders(ledger), said)
    facts.write_text('{"trades_at_zero": "often"}')
    for option, words in (("trades_at_zero=2", "trades_at_zero is true or false"),
                          (facts, 'syminfo.trades_at_zero must be true or false, got "often"')):
        _, said = live.run(feed(bar(6, ZERO)), "--syminfo", option, code=1)
        assert words in said, said


def a_missing_bar(live):
    """One that is missing in front of it is missing all the same."""
    _, said = live.run([bar(3, RISE), bar(4, FILL), bar(6, ZERO)], code=1)
    assert "the first missing bar opens at 2024-01-01 00:05 (UTC)" in said, said


def closed_hours(live):
    """Noughts for the time in which the market is closed, and one for a bar that has come: no bar is due there."""
    beside = [bar(at, ZERO) for at in (9, 10, 11, 700, 1439)]
    ledger, said = live.run([*feed(bar(6, CALM)), bar(9, CALM), *beside, bar(1440, CALM), bar(1441, CALM)],
                            "--session", "0000-0010")
    assert orders(ledger) == [BOUGHT], orders(ledger)
    assert counts(said) == [1, 5] and "first_time: 00:09, last_day: 2024-01-01, last_time: 23:59," in named(said)[1], (
        said)


def finer_bars(live):
    """A chart bar of five minutes ends with the nought in its last one, in the feed as well as in the history, and five
    noughts make no chart bar."""
    prices = {**dict.fromkeys(range(5, 9), UNDER), 9: RISE, 10: FILL, **dict.fromkeys(range(11, 19), CALM),
              **dict.fromkeys(range(25, 35), CALM)}
    ledgers = [live.run([bar(at, prices[at]) if at in prices else none(at) for at in range(5, 35)], "--input-tf", "1",
                        chart="5", history=[bar(at, UNDER) for at in range(5)])[0]
               for none in (lambda at: quiet(at + 1), lambda at: bar(at, ZERO))]
    assert [orders(ledger) for ledger in ledgers] == [[BOUGHT]] * 2, [orders(ledger) for ledger in ledgers]
    assert states(ledgers[0]) == states(ledgers[1])
    # The same rows as history. The bar of 0:15 has no trade in its last minute, and there is none of 0:20.
    rows = [bar(at, UNDER) for at in range(5)] + [bar(at, prices.get(at, ZERO)) for at in range(5, 35)]
    for length in 5, 19, 20, 23, 25, 27:
        ledger, said = live.run(rows[length:], "--input-tf", "1", chart="5", history=rows[:length])
        assert (HELD in said) == (length > 5) and live.chart_bars(ledger) == 6, (length, live.chart_bars(ledger), said)


def days(live):
    """A chart of days, with noughts for a Saturday and for a weekday."""
    def day(date, prices):
        return bar((date - 1) * 24 * 60 + 9 * 60 + 30, prices)

    ledger, said = live.run([day(4, RISE), day(5, FILL), day(6, ZERO), day(8, CALM), day(9, ZERO), day(10, CALM),
                             day(11, CALM)], "--session", "0930-1600", chart="D",
                            history=[day(date, UNDER) for date in (1, 2, 3)])
    assert orders(ledger) == [BOUGHT] and counts(said) == [1, 2], (orders(ledger), said)
    assert "first_day: 2024-01-06, first_time: 09:30, last_day: 2024-01-09, last_time: 09:30," in named(said)[1], said


def days_stamped_elsewhere(live):
    """A file can stamp its days at a midnight by UTC, nine hours ahead of the opening in New York, or at the close. A
    day without a trade is told by its opening all the same. The noughts of a Saturday stand for no bar, though such a
    row names the Friday or the Monday, and the run goes on also where the history ends with one."""
    hours = "--session", "0400-2000", "--timezone", "America/New_York"
    prices = {**dict.fromkeys(range(1, 11), UNDER), 11: RISE, 12: FILL, **dict.fromkeys(range(13, 19), CALM),
              **dict.fromkeys((2, 6, 7, 13, 14, 16), ZERO)}
    for stamped in -24 * 60, 60:
        rows = [bar(date * 24 * 60 + stamped, prices[date]) for date in range(1, 19)]
        for length, sent, count in (10, [BOUGHT], [3, 4, 6]), (13, [], [4, 5, 6]), (14, [], [5, 6]), (16, [], [6]):
            ledger, said = live.run(rows[length:], *hours, chart="D", history=rows[:length])
            assert orders(ledger) == sent and (HELD in said) == (not sent) and counts(said) == count, (
                stamped, length, orders(ledger), said)
            assert ("first_day: 2024-01-02, first_time: 04:00, last_day: 2024-01-16, last_time: 04:00," in
                    named(said)[-1]), (stamped, length, said)


def a_week_behind_a_day_off(live):
    """A week without a trade is one bar, also where its Monday, by which the file stamps it, is a day off."""
    weeks = [bar((date - 1) * 24 * 60, prices) for date, prices in
             ((1, UNDER), (8, UNDER), (15, ZERO), (22, RISE), (29, FILL), (36, CALM))]
    for length in 2, 3:
        ledger, said = live.run(weeks[length:], "--session", "0400-2000", "--timezone", "America/New_York",
                                "--syminfo", "session_holidays=20240115", chart="W", history=weeks[:length])
        assert orders(ledger) == [BOUGHT] and counts(said) == [1], (length, orders(ledger), said)
        assert "first_day: 2024-01-16, first_time: 04:00," in named(said)[0], (length, said)


def another_start(live):
    """A start that goes on from the saved state counts on, and one that plays every input again counts again. A ledger
    in which an earlier version took the 0 for a price can't go on, and the refusal says why."""
    events = [*feed(bar(6, ZERO)), bar(9, ZERO), bar(10, CALM)]
    whole, _ = live.run(events)
    part, _ = live.run(events, "--max-events", "4")
    assert live.kept(part)["count"] == 1, live.kept(part)
    again = part.with_name("again.sqlite3")
    shutil.copy(part, again)
    for ledger, begins in (part, "loaded the state saved behind input 4 "), (again, ""):
        _, said = live.run(events, ledger=ledger)
        assert begins in said and ("loaded the state" in said) == bool(begins) and counts(said) == [1, 2], said
        assert "first_time: 00:06, last_day: 2024-01-01, last_time: 00:09, " in named(said)[1], said
        assert live.kept(ledger)["count"] == 2, live.kept(ledger)
        assert orders(ledger) == [BOUGHT] and inputs(ledger) == inputs(whole), orders(ledger)
    older, _ = live.run(feed(bar(6, CALM)))
    with contextlib.closing(sqlite3.connect(older)) as store:
        store.execute("UPDATE inputs SET canonical_json=? WHERE input_index=3", (json.dumps(bar(6, ZERO)),))
        store.commit()
    Path(f"{older}.state").unlink()
    _, said = live.run(feed(bar(6, ZERO)), ledger=older, code=1)
    assert ("input 4 has a price at or below 0, and the version that recorded it took that for a price: begin a new "
            "ledger") in said, said


def other_ways_in(live):
    """In a message with several events, with the orders' own events in the record, and for a program on the engine."""
    events = feed(bar(6, ZERO))
    ledger, _ = live.run([events[:3], events[3:]])
    assert orders(ledger) == [BOUGHT], orders(ledger)
    zero, told = (messages(live.run(feed(place), "--order-events")[0]) for place in (bar(6, ZERO), quiet(7)))
    assert len(zero) > 1 and zero == told, (zero, told)
    (live.folder / "settings.json").write_text(json.dumps(SETTINGS))
    zero, told = (live.run(feed(place), "--native-config", live.folder / "settings.json", strategy=live.native)
                  for place in (bar(6, NONE), quiet(7)))
    assert states(zero[0]) == states(told[0]) and orders(zero[0]) == orders(told[0]) != [], orders(zero[0])
    assert counts(zero[1]) == [1] and "trades_at_zero" not in zero[1], zero[1]


def main(*libraries):
    failed = 0
    for scene in (bars, trades, with_and_without_a_position, in_the_history, the_history_decides, by_the_users_word,
                  a_missing_bar, closed_hours, finer_bars, days, days_stamped_elsewhere, a_week_behind_a_day_off,
                  another_start, other_ways_in):
        with tempfile.TemporaryDirectory(prefix="pf-live-price-of-zero-") as folder:
            try:
                scene(Live(*libraries, folder))
                print(f"PASS {scene.__name__}", flush=True)
            except AssertionError as error:
                failed += 1
                print(f"FAIL {scene.__name__}: {error}", flush=True)
    sys.exit(bool(failed))


if __name__ == "__main__":
    main(*sys.argv[1:])
