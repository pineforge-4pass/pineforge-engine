# SPDX-License-Identifier: Apache-2.0
"""A live run on a chart that comes from shorter bars, of an hour as of three days, has the chart bars, the requested
bars and the trades of its backtest: pineforge-live beside pineforge-run over the same bars. The strategy writes down
each chart bar on which it is calculated. Hours, days off and prices are made up. Every weekday trades that a case
doesn't leave out."""
from concurrent.futures import ThreadPoolExecutor
from datetime import date, datetime, time, timedelta
import json
import math
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
from zoneinfo import ZoneInfo

from native_live_report_e2e import write_csv
from test_batch_missing_values import invoke
from test_market_profiles import FOLDER, installed
from test_native_live_declared_settings import DEFAULTS

# The time zone, the hours, the symbol's type, and the parts of a trading day in minutes from its midnight. A part
# that begins below zero opens on the evening before, in front of a Monday in Asia/Taipei on Friday's.
MARKETS = {
    "new_york": ("America/New_York", "0930-1600", "stock", ((570, 960),)),
    "hong_kong": ("Asia/Hong_Kong", "0930-1200,1300-1600", "stock", ((570, 720), (780, 960))),
    "chicago": ("America/Chicago", "1700-1600", "futures", ((-420, 960),)),
    "taipei": ("Asia/Taipei", "1500-0500,0845-1345", "futures", ((-540, 300), (525, 825))),
    "all_days": ("UTC", "24x7", "crypto", ((0, 1440),)),
    # With early and late trading, and with a break that ends inside an hour.
    "new_york_long": ("America/New_York", "0400-2000:23456", "stock", ((240, 1200),)),
    "berlin_long": ("Europe/Berlin", "0800-2200:23456", "stock", ((480, 1320),)),
    "chicago_break": ("America/Chicago", "1900-0745U0830-1320:23456", "futures", ((-300, 465), (510, 800))),
    # Each day closes where the next one opens.
    "round_the_clock": ("America/New_York", "1700-1700:23456", "index", ((-420, 1020),)),
}
EVERY_CHART = ("new_york", "hong_kong", "chicago", "taipei", "all_days")
# Where the live run goes on: in the middle of a day, at the turn of the year, behind a close inside a chart bar.
LIVE_FROM = {"2D": (date(2025, 1, 8), True), "3D": (date(2025, 1, 1), False), "5D": (date(2025, 1, 3), False)}


def dates(market, first="20241202", last="20250228", without=()):
    """The dates that trade: weekdays, or every date round the clock."""
    day, end = (datetime.strptime(text, "%Y%m%d").date() for text in (first, last))
    while day <= end:
        if (market == "all_days" or day.weekday() < 5) and f"{day:%Y%m%d}" not in without:
            yield day
        day += timedelta(days=1)


def bars_of(market, step, days, short={}, prints=None, breaks=False):
    """These dates' bars, each with its date. `step` is a number of minutes or 1D, and `short` has the parts of short
    days. With `prints`, the dates that lack one, a day ends with one more bar, stamped at the close itself. With
    `breaks` so does each part of it."""
    zone, parts, bars, count = ZoneInfo(MARKETS[market][0]), MARKETS[market][3], [], 0

    def price(index):
        return round(100 + 15 * math.sin(index / 4), 2)

    def stamp(day, minutes):
        return int((datetime.combine(day, time(), zone) + timedelta(minutes=minutes)).timestamp() * 1000)

    def add_print(day, minutes):
        last = round(price(count) + 0.25, 2)
        bars.append((day, dict(ts_open=stamp(day, minutes), o=last, h=last, l=last, c=last, v=0.1)))

    for day in days:
        for begin, end in short.get(day, parts):
            opens = day - timedelta(days=2) if market == "taipei" and begin < 0 and day.weekday() == 0 else day
            for minutes in [begin] if step == "1D" else range(begin, end, int(step)):
                # Each bar opens at the close before it and moves two points beyond both of its ends. The volumes are
                # fractions, whose sum depends on the order in the last digit.
                first, last = price(count), price(count + 1)
                bars.append((day, dict(ts_open=stamp(opens, minutes), o=first, h=round(max(first, last) + 2, 2),
                                       l=round(min(first, last) - 2, 2), c=last, v=round(0.1 + count % 7 / 10, 1))))
                count += 1
            if step == "1D":
                break
            if breaks and end != short.get(day, parts)[-1][1]:
                add_print(day, end)
        if prints is not None and day not in prints:
            add_print(day, short.get(day, parts)[-1][1])
    return bars


def facts(market, told):
    """The same settings for both programs: the backtest's file and the live run's options."""
    zone, hours, kind, _ = MARKETS[market]
    record = dict(type=kind, currency="USD", mintick=0.01, timezone=zone, session=hours)
    options = ["--session", hours, "--timezone", zone]
    for name in ("type", "currency", "mintick"):
        options += ["--syminfo", f"{name}={record[name]}"]
    for name, value in told:
        options += ["--syminfo", f"{name}={value}"]
        if name == "session_holidays":
            record.setdefault(name, []).append(int(value))
        elif name == "session_corrections":
            day, own = value.split("=")
            record.setdefault(name, []).append([int(day), own])
        else:
            record[name] = int(value) if str(value).isdigit() else value
    return record, options


def script(on_close, request):
    """What tells the strategy its orders and its request, and what it declares, as a converted script does."""
    requests = [dict(function="request.security", symbol="syminfo.tickerid", timeframe=request,
                     lookahead="barmerge.lookahead_off", gaps="barmerge.gaps_off", heikinashi=False,
                     feed="chart")] if request else []
    needs = ("auxiliary_security_feeds", "native_security_feeds", "fx_curve", "recorded_series",
             "historical_probe_overrides", "intrabar_persistence")
    receipt = dict(version=1, declarations=dict(DEFAULTS, process_orders_on_close=on_close), requests=requests,
                   requirements=dict.fromkeys(needs, False), unresolved=[])
    confirmed = dict(version=1, requests=[dict(each, expression="close") for each in requests],
                     orders=["entry:market"], intrabar_persistence=False)
    return dict(TEST_ON_CLOSE="1" if on_close else "", TEST_REQUEST=request or "",
                PINEFORGE_TEST_RECEIPT=json.dumps(receipt), PINEFORGE_TEST_CONFIRMED=json.dumps(confirmed))


def seen(path):
    """The chart bars that the strategy wrote down, each with the last whole bar of its request: time, open, high,
    low, close and volume of both."""
    return [tuple(map(float, line.split())) for line in path.read_text().splitlines()]


def closed(report):
    """The closed trades. The backtest writes the side as a word, the live run as a number."""
    return [(trade["entry_time"], trade["exit_time"], trade["entry_price"], trade["exit_price"], trade["qty"],
             bool(trade["is_long"]) if "is_long" in trade else trade["side"] == "long")
            for trade in report["trades"] if not trade["open_at_end"]]


class Play:
    """A chart that comes from these bars, in both programs. The live run knows those before `live_from`."""

    def __init__(self, programs, work, market, step, chart, bars, live_from=None, told=(), on_close=False,
                 request=None):
        self.run, self.live, self.library = programs
        self.work = Path(tempfile.mkdtemp(dir=work))
        self.market, self.step, self.chart = market, step, chart
        self.what = f"{market}, chart {chart} from bars of {step}{', orders on the close' if on_close else ''}"
        self.env = script(on_close, request)
        day, middle = live_from or LIVE_FROM[chart]
        self.bars = [bar for _, bar in bars]
        self.known = sum(of < day for of, _ in bars) + (sum(of == day for of, _ in bars) // 2 if middle else 0)
        self.events = [dict(type="bar", bar=bar) for bar in self.bars[self.known:]]
        self.tell(told)
        write_csv(self.work / "all.csv", self.bars)
        write_csv(self.work / "warmup.csv", self.bars[:self.known])

    def tell(self, told):
        self.record, self.options = facts(self.market, told)

    def backtest(self):
        (self.work / "facts.json").write_text(json.dumps(self.record))
        report = invoke([self.run, "--so", self.library, "--ohlcv", self.work / "all.csv", "--input-tf", self.step,
                         "--script-tf", self.chart, "--syminfo", self.work / "facts.json", "--spill-dir", self.work],
                        0, TEST_CHART_BARS=str(self.work / "backtest.bars"), **self.env)
        return seen(self.work / "backtest.bars"), closed(report)

    def start(self, *options, ledger="ledger.sqlite", code=0):
        """Starts the live run, a second time on the same ledger, and gives what it says."""
        (self.work / "feed.jsonl").write_text("".join(json.dumps(event) + "\n" for event in self.events))
        result = subprocess.run(
            [self.live, "run", "--strategy", self.library, "--warmup", self.work / "warmup.csv", "--feed",
             self.work / "feed.jsonl", "--ledger", self.work / ledger, "--mode", "bars", "--input-tf", self.step,
             "--script-tf", self.chart, "--symbol", "TEST:EXAMPLE", *self.options, *options],
            capture_output=True, text=True,
            env=dict(os.environ, TEST_CHART_BARS=str(self.work / "live.bars"), **self.env))
        assert result.returncode == code, f"{self.what}: exit {result.returncode}, not {code}: {result.stderr[-1500:]}"
        return result.stderr

    def report(self, ledger="ledger.sqlite"):
        result = subprocess.run([self.live, "report", "--ledger", self.work / ledger], capture_output=True, text=True)
        assert result.returncode == 0, f"{self.what}: no report: {result.stderr[-1500:]}"
        return json.loads(result.stdout)


def shown(bar):
    if bar is None:
        return "none"
    one, other = (f"{datetime.fromtimestamp(bar[at] / 1000, ZoneInfo('UTC')):%Y-%m-%d %H:%M} UTC {bar[at + 1:at + 6]}"
                  for at in (0, 6))
    return one + (f" with the request's bar of {other}" if bar[6] else "")


def same_bars(play, want, got):
    """Where the bars end inside a chart bar, the backtest alone shows it."""
    for index in range(max(len(got), len(want) - 1)):
        one, other = (bars[index] if index < len(bars) else None for bars in (want, got))
        assert one == other, f"OTHER BARS {play.what}: bar {index} in the backtest {shown(one)}, live {shown(other)}"
    assert len(got) >= 2, f"NOT COMPARED {play.what}: {len(got)} chart bars"


def alike(play, trades_inside=True, ledger="ledger.sqlite"):
    """The live run's chart bars and trades are the backtest's."""
    want, tested = play.backtest()
    got, made = seen(play.work / "live.bars"), closed(play.report(ledger)["report"])
    same_bars(play, want, got)
    last = got[-1][0]
    tested, made = ([trade for trade in trades if trade[1] <= last] for trades in (tested, made))
    assert tested == made, f"OTHER TRADES {play.what}: backtest {tested}, live {made}"
    # The stop and the limit fill at prices that no chart bar opens with.
    opens, first = {bar[1] for bar in got}, play.bars[play.known]["ts_open"]
    inside = [trade for trade in made if trade[0] >= first and trade[2] not in opens and trade[3] not in opens]
    assert inside or not trades_inside, f"NOT COMPARED {play.what}: no live trade inside the chart bars: {made}"


def in_time(play):
    """An order that fills at a chart bar's close comes with the last of the bars in it, whose close is its price."""
    with sqlite3.connect(play.work / "ledger.sqlite") as ledger:
        closes = [json.loads(text)["bar"]["c"] for text, in
                  ledger.execute("SELECT canonical_json FROM inputs ORDER BY input_index")]
        orders = [(closes[index], json.loads(text)["order"]) for index, text in
                  ledger.execute("SELECT input_index, payload FROM events ORDER BY ordinal")]
    # A fill's price is a whole number of steps of 0.01, which can differ from the bar's text in the last digit.
    sales = [(close, round(order["price"], 2)) for close, order in orders
             if (order["id"], order["leg"]) == ("Down", "entry")]
    assert sales, f"NOT COMPARED {play.what}: no order at a close"
    assert all(close == price for close, price in sales), f"LATE {play.what}: close of the bar and price: {sales}"


def same_ledger(play, other):
    """Two ledgers of the same run hold the same inputs, orders and reports, each at the same place."""
    def rows(name):
        with sqlite3.connect(play.work / name) as ledger:
            return [ledger.execute(query).fetchall() for query in (
                "SELECT input_index, canonical_json, state_hash FROM inputs ORDER BY input_index",
                "SELECT ordinal, input_index, event_id, payload FROM events ORDER BY ordinal",
                "SELECT input_cursor, payload FROM report_snapshots ORDER BY input_cursor",
                "SELECT input_cursor, digest FROM report_integrity ORDER BY input_cursor")]

    for what, want, got in zip(("input", "order", "report", "digest"), rows(other), rows("ledger.sqlite")):
        for index in range(max(len(want), len(got))):
            one, two = (some[index] if index < len(some) else None for some in (want, got))
            assert one == two, (f"OTHER LEDGER {play.what}: {what} {index} is {str(two)[:400]}, "
                                f"in {other} {str(one)[:400]}")


def check(play, on_close=False, trades_inside=True):
    play.start()
    alike(play, trades_inside)
    if on_close:
        in_time(play)


def together(checks):
    with ThreadPoolExecutor(4) as workers:
        for done in [workers.submit(*each) for each in checks]:
            done.result()


def several_days(programs, work, market):
    """Charts of two, three and five days. Round the clock on all days they were right before, too."""
    # The first chart bar of each opens with the first bar.
    days = list(dates(market, "20241126" if market == "all_days" else "20241202"))
    checks = []
    for step, on_close in (("30", False), ("30", True), ("1D", True)):
        bars = bars_of(market, step, days)
        checks += [(check, Play(programs, work, market, step, chart, bars, on_close=on_close), on_close)
                   for chart in LIVE_FROM]
    together(checks)


def other_charts(programs, work, market):
    """Charts of minutes, of one day, of weeks and of months."""
    live_from, checks = (date(2025, 1, 7), False), []
    for step, charts, span in (("30", ("D", "W", "2W", "M"), ()), ("1D", ("W", "2W", "M"), ()),
                               ("15", ("45", "60"), ("20241230", "20250117"))):
        bars = bars_of(market, step, dates(market, *span))
        checks += [(check, Play(programs, work, market, step, chart, bars, live_from), False, False)
                   for chart in charts]
    together(checks)


def days_off(programs, work):
    """Days off and short days that the run is told, in the history, at the turn of the year and in the feed."""
    off, checks = ("20241225", "20250101", "20250109", "20250128"), []
    for market, early in (("new_york", ("20241224", "20250114")), ("taipei", ())):
        told = [("session_holidays", day) for day in off]
        told += [("session_corrections", f"{day}=0930-1300") for day in early]
        short = {datetime.strptime(day, "%Y%m%d").date(): ((570, 780),) for day in early}
        for step in ("30", "1D"):
            bars = bars_of(market, step, dates(market, without=off), short)
            checks += [(check, Play(programs, work, market, step, chart, bars, told=told)) for chart in LIVE_FROM]
    together(checks)


def listed(days, late=None):
    """The list of all trading days of New York, as a run is told it. The day `late` trades on up to 19:00."""
    zone, told = ZoneInfo(MARKETS["new_york"][0]), []
    for index, day in enumerate(days):
        for name, hour, minute in (("open", 9, 30), ("close", 19 if day == late else 16, 0)):
            at = datetime.combine(day, time(hour, minute), zone).timestamp()
            told.append((f"symbol_calendar_{name}:{index}", int(at * 1000)))
    return [*told, ("symbol_calendar_days", len(told) // 2)]


def trading_days(programs, work):
    """The list of all trading days, which begins a year before the bars and leaves out the days off. These lie in the
    feed: the check of the history goes by session_holidays alone."""
    off, checks = ("20250109", "20250128"), []
    told = listed(dates("new_york", "20231201", without=("20231225", "20240101", *off)))
    for step in ("30", "1D"):
        bars = bars_of("new_york", step, dates("new_york", without=off))
        checks += [(check, Play(programs, work, "new_york", step, chart, bars, told=told)) for chart in LIVE_FROM]
    together(checks)


def closes_late(programs, work, chart):
    """The list of all trading days alone says that one day trades on for three hours behind the usual close. The chart
    bar in which that close lies goes on there. So the bar of 15:30 brings no order: this one comes with the last of
    the bars in the chart bar, and the run has its backtest's bars and trades."""
    late, days = date(2025, 1, 13), list(dates("new_york", "20250102", "20250124"))
    bars = bars_of("new_york", "30", days, {late: ((570, 1140),)})
    # On each of these charts the bar in question is the fourth of a round, which closes the trade before it.
    play = Play(programs, work, "new_york", "30", chart, bars, (date(2025, 1, 8), True), listed(days, late), True)

    def sent_with(hour, minute):
        at = datetime.combine(late, time(hour, minute), ZoneInfo(MARKETS["new_york"][0])).timestamp() * 1000
        with sqlite3.connect(play.work / "ledger.sqlite") as ledger:
            return [json.loads(text)["order"] for text, event in ledger.execute(
                        "SELECT payload, canonical_json FROM events JOIN inputs USING (input_index) ORDER BY ordinal")
                    if json.loads(event)["bar"]["ts_open"] == at]

    usual_end = [day for day, _ in bars[play.known:]].index(late) + 13  # the bars up to the one of 15:30
    play.start("--max-events", str(usual_end))
    early = sent_with(15, 30)
    assert not early, f"TOO EARLY {play.what}: with the bar of 15:30 goes out {early}"
    check(play, True, False)
    assert sent_with(*{"60": (16, 0), "240": (17, 0), "D": (18, 30)}[chart]), f"NOT COMPARED {play.what}: no order"


def named_late(programs, work):
    """A day off or an early close that nobody named stops the run at the next bar. It is named then, and the run goes
    on with the same ledger. What the last bars had left open, such as a chart bar that the early close cuts short,
    ends with them, and the ledger becomes that of a run which knew the day from the start. But if the last bar has
    brought an order, the day comes too late: the refusal says what to do, and a new ledger has the backtest's bars."""
    def late(play, told, missing=None, goes_on=True, options=(), notice=None):
        said = play.start(*options, code=1 if missing else 0)
        assert not missing or f"the first missing bar opens at {missing} (America/New_York)" in said, said
        play.tell([told])
        if not goes_on:
            said = play.start(code=1)
            assert ("pineforge-live: native replay state/action count mismatch. If session_holidays or "
                    "session_corrections has a new day since the last start, it came too late for this ledger: begin a "
                    "new one") in said, said
            play.start(ledger="new.sqlite")
            return alike(play, False, "new.sqlite")
        said = play.start()
        assert not notice or notice in said, said
        alike(play, False)
        play.start(ledger="known.sqlite")
        same_ledger(play, "known.sqlite")
        # Every later start finds the ledger as it is.
        for _ in range(2):
            said = play.start()
            assert "anew" not in said, said
        return same_ledger(play, "known.sqlite")

    def run_of(step, chart, bars, live_from=(date(2025, 1, 8), True), **more):
        return Play(programs, work, "new_york", step, chart, bars, live_from, **more)

    checks, every_day = [], list(dates("new_york"))
    # The chart bars of two days have the 13th and the 14th, or if the 14th is off, the 13th and the 15th.
    for day, goes_on in (("20250114", True), ("20250115", False)):
        bars = bars_of("new_york", "30", dates("new_york", without=(day,)))
        checks.append((late, run_of("30", "2D", bars), ("session_holidays", day), f"2025-01-{day[-2:]} 09:30",
                       goes_on))

    # On the 14th trading is over at 13:00. The history ends inside a day, or with the short day itself: then nothing
    # is recorded yet when the run stops.
    early, half_hour = ("session_corrections", "20250114=0930-1300"), 1800000
    close = int(datetime(2025, 1, 14, 13, tzinfo=ZoneInfo(MARKETS["new_york"][0])).timestamp() * 1000)
    short = bars_of("new_york", "30", every_day, {date(2025, 1, 14): ((570, 780),)})
    last = [bar["ts_open"] for _, bar in short].index(close - half_hour)
    for chart in ("60", "240", "D", "2D"):
        checks += [(late, run_of("30", chart, short, *live_from), early, "2025-01-14 13:00")
                   for live_from in ((), ((date(2025, 1, 15), False),))]
    # This feed says the time as well. So three more inputs lie behind the last bar when the run stops.
    timed = run_of("30", "D", short)
    behind = last + 1 - timed.known
    timed.events[behind:behind] = [dict(type="time", ts=close + count * half_hour) for count in range(3)]
    checks.append((late, timed, early, None, True, ("--max-events", str(behind + 3)), "Inputs recorded anew: 4"))

    # The Friday is off. Then a week is over with the Thursday.
    friday, off = ("session_holidays", "20250117"), [day for day in every_day if day != date(2025, 1, 17)]
    for step in ("30", "1D"):
        bars = bars_of("new_york", step, off)
        checks += [(late, run_of(step, "W", bars, *live_from), friday, "2025-01-17 09:30")
                   for live_from in ((), ((date(2025, 1, 20), False),))]

    # A requested day or week is over there, too, on a chart whose own bars end with the hours. With the orders on the
    # close every fourth chart bar brings none, such as the first one.
    checks.append((late, run_of("30", "30", short[last % 4:], on_close=True, request="1D"), early, "2025-01-14 13:00"))
    bars = bars_of("new_york", "30", off[off.index(date(2025, 1, 16)) % 4:])
    checks.append((late, run_of("30", "D", bars, on_close=True, request="1W"), friday, "2025-01-17 09:30"))
    together(checks)


def profile_learns_days_off(programs, work):
    """A market profile without days off gets them with an update of PineForge. The run has stopped at the first day off
    that came, and goes on with its ledger from there as one that knew the days ahead from its start: it passes the next
    day off and the next early close. What the profile says now of days that the run has played, in its history or live,
    moves no order, and each start names these days."""
    run, live, library = programs
    program = installed(Path(live), work)
    zone, hours, kind, ((opens, _),) = MARKETS["chicago"]

    def profile(off=(), short=()):
        days = dict(session_holidays=off, session_corrections=[[day, "1700-1200"] for day in short]) if off else {}
        (program.parents[1] / FOLDER / "futures.json").write_text(json.dumps(dict(
            profile=dict(name="Made-up futures", checked="2025-01-02", source="made up for this test",
                         days_off_until="2025-12-31" if off else None),
            syminfo=dict(type=kind, timezone=zone, session=hours, mintick=0.01, currency="USD", **days))))

    # The first day off is 20 January. One more lies ahead, and a day that closes at noon. No start takes a history with
    # a day off in it that nobody has named. So those of the past lie in front of it, or on two days that traded all the
    # same, the 9th and the 10th, and the run has its orders of them.
    short = {date(2025, 2, 20): ((opens, 720),)}
    bars = bars_of("chicago", "30", dates("chicago", "20250102", without=("20250120", "20250217")), short)
    plays = [Play((run, program, library), work, "chicago", "30", chart, bars, (date(2025, 1, 8), True),
                  [("session_holidays", 20250120), ("session_holidays", 20250217),
                   ("session_corrections", "20250220=1700-1200")]) for chart in ("240", "D", "2D", "W")]
    for play in plays:
        play.options = ["--market-profile", "futures"]

    def each(*said, **options):
        with ThreadPoolExecutor(4) as workers:
            for play, screen in zip(plays, workers.map(lambda play: play.start(**options), plays)):
                assert all(text in screen for text in said), (play.what, said, screen)

    profile()
    each("the first missing bar opens at 2025-01-19 17:00 (America/Chicago)", code=1)
    learned = [20241225, 20250101, 20250110, 20250120, 20250217], [20241224, 20250109, 20250220]
    of_the_past = ("the ledger goes on with its own: session_corrections new 20241224 1700-1200, 20250109 1700-1200; "
                   "session_holidays new 20241225, 20250101, 20250110. ")
    profile(*learned)
    each("the market profile has other days ahead now: session_corrections new 20250220 1700-1200; session_holidays "
         "new 20250120, 20250217", of_the_past)
    profile([20250120, 20250217], [20250220])
    each(ledger="known.sqlite")
    for play in plays:
        alike(play, False)
        same_ledger(play, "known.sqlite")
    # Every later start finds the ledger as it is.
    profile(*learned)
    each(of_the_past)
    for play in plays:
        same_ledger(play, "known.sqlite")


def restart(programs, work):
    """A run that was stopped twice, each time inside a day and inside a chart bar, ends as one without a stop."""
    def stopped(play):
        play.start(ledger="whole.sqlite")
        for options in (("--max-events", "25"), ("--max-events", "30"), ()):
            play.start(*options)
        assert play.report() == play.report("whole.sqlite"), f"{play.what}: another report behind a stop"
        same_ledger(play, "whole.sqlite")
        alike(play, play.chart in LIVE_FROM)

    bars, middle = bars_of("new_york", "30", dates("new_york")), (date(2025, 1, 8), True)
    together([(stopped, Play(programs, work, "new_york", "30", chart, bars, LIVE_FROM.get(chart, middle)))
              for chart in (*LIVE_FROM, "60", "240", "D", "W")])


def quiet_times(programs, work):
    """At each close a `time` event says that nothing more traded. On one day trading had ended early by then."""
    bars = bars_of("new_york", "30", dates("new_york"), {date(2025, 1, 14): ((570, 870),)})
    checks = []
    for chart in LIVE_FROM:
        play = Play(programs, work, "new_york", "30", chart, bars)
        live, play.events = bars[play.known:], []
        for index, (day, bar) in enumerate(live):
            play.events.append(dict(type="bar", bar=bar))
            if index + 1 == len(live) or live[index + 1][0] != day:
                close = datetime.combine(day, time(16), ZoneInfo(MARKETS["new_york"][0])).timestamp()
                play.events.append(dict(type="time", ts=int(close * 1000)))
        checks.append((check, play))
    together(checks)


def closing_prints(programs, work):
    """The last chart bar of a day holds the closing print, and comes with it. In one of the plays a day has none."""
    checks = []
    for on_close, without in ((True, ()), (False, (date(2025, 1, 14),))):
        bars = bars_of("new_york", "30", dates("new_york"), prints=without)
        checks += [(check, Play(programs, work, "new_york", "30", chart, bars, told=[("closing_prints", 1)],
                                on_close=on_close), on_close) for chart in LIVE_FROM]
    together(checks)


def requests(programs, work):
    """A request for a week shows the backtest's bars. One for a day, below the chart's period, is refused."""
    def weeks(play):
        check(play)
        shown_weeks = {bar[6] for bar in seen(play.work / "live.bars")}
        assert len(shown_weeks) > 8, f"NOT COMPARED {play.what}: the request has shown {len(shown_weeks)} weeks"

    checks = []
    for market in ("new_york", "taipei"):
        for step in ("30", "1D"):
            bars = bars_of(market, step, dates(market))
            checks += [(weeks, Play(programs, work, market, step, chart, bars, request="1W")) for chart in ("2D", "3D")]
    together(checks)
    said = Play(programs, work, "new_york", "30", "2D", bars_of("new_york", "30", dates("new_york")),
                request="1D").start(code=1)
    assert "request.security.timeframe (1D is below the chart's 2D: " in said, said


def early_and_late(programs, work):
    """A requested day or week of a share that trades early and late has the bars of the regular hours alone. These
    begin or end inside an hour of the chart. The requested bar is the backtest's all the same: its opening, high, low,
    close and volume."""
    checks = []
    for market, regular, every in (("new_york_long", "0930-1600", "0400-2000"),
                                   ("berlin_long", "0900-1730", "0800-2200")):
        told = [("session_kind", "extended"), ("regular_hours", regular), ("extended_hours", every)]
        bars = bars_of(market, "30", dates(market, "20241216", "20250131"))
        checks += [(check, Play(programs, work, market, "30", chart, bars, (date(2025, 1, 7), False), told,
                                request=request), False, False)
                   for chart in ("60", "240") for request in ("1D", "1W")]
    together(checks)


def no_multiple(programs, work):
    """A requested bar can end inside a chart bar, such as an hour on a chart of 45 minutes or a month on one of
    weeks. It has the shorter bars up to its own end."""
    checks = []
    for step, chart, request in (("15", "45", "60"), ("15", "30", "45"), ("30", "60", "90"), ("1D", "W", "1M")):
        bars = bars_of("new_york", step, dates("new_york", *(() if step == "1D" else ("20241230", "20250117"))))
        checks.append((check, Play(programs, work, "new_york", step, chart, bars, (date(2025, 1, 7), False),
                                   request=request), False, False))
    together(checks)


def break_inside_an_hour(programs, work):
    """The hours count on over the break behind the night. So the first hour by day has the time at which it opened by
    that count, and not the time of its first bar."""
    bars = bars_of("chicago_break", "15", dates("chicago_break", "20241230", "20250117"))
    together([(check, Play(programs, work, "chicago_break", "15", "60", bars, (date(2025, 1, 7), False),
                           request=request), False, False) for request in (None, "1D")])


def time_before_a_print(programs, work):
    """A feed says the time at a close, or a minute before it, and sends its closing print then. The chart bar that ends
    there waits for the print until a time behind the close, also where a break inside the day cuts it short. On two
    days nothing trades in the last hour and a half, and on one the feed says a second later that no print comes."""
    thin, none, checks = (date(2025, 1, 8), date(2025, 1, 9)), date(2025, 1, 10), []
    for market, step, prints, charts in (("new_york", "5", 1, ("60", "240", "D")),
                                         ("hong_kong", "15", 2, ("60", "D"))):
        zone, bars = ZoneInfo(MARKETS[market][0]), []
        for day, bar in bars_of(market, step, dates(market, "20241230", "20250117"), prints=(none,),
                                breaks=prints == 2):
            at = datetime.fromtimestamp(bar["ts_open"] / 1000, zone).time()
            if day not in thin or not time(14, 20) < at < time(16):
                bars.append((day, bar))
        for chart in charts:
            play = Play(programs, work, market, step, chart, bars, (date(2025, 1, 7), False),
                        [("closing_prints", prints)])
            play.events = []
            for (day, bar), (following, _) in zip(bars[play.known:], [*bars[play.known + 1:], (None, None)]):
                if bar["h"] == bar["l"]:  # the print
                    before = day == thin[1] and following != day
                    play.events.append(dict(type="time", ts=bar["ts_open"] - (60000 if before else 0)))
                play.events.append(dict(type="bar", bar=bar))
                if day == none and following != day:
                    close = int(datetime.combine(day, time(16), zone).timestamp() * 1000)
                    play.events.append(dict(type="time", ts=close + 1000))
            checks.append((check, play, False, False))
    together(checks)


def prints_round_the_clock(programs, work):
    """Round the clock a feed has a closing print of its own only where no day opens at the close, as on a Friday. A
    week ends with this print. On a chart of days the print is a bar by itself, in the live run as in its backtest."""
    days = list(dates("round_the_clock"))
    bars = bars_of("round_the_clock", "30", days, prints=[day for day in days if day + timedelta(days=1) in days])
    together([(check, Play(programs, work, "round_the_clock", "30", chart, bars, (date(2025, 1, 8), True),
                           [("closing_prints", 1)]), False, False) for chart in ("D", "W")])


def before_a_weekend(programs, work):
    """These hours name no days. A week, two weeks or a month in front of a weekend are over with Friday's last bar all
    the same, and an order at their close comes with it."""
    # May ends on a Saturday, and the sale at a month's close falls on May.
    days, checks = list(dates("new_york", "20241104", "20250613")), []
    for step in ("30", "1D"):
        bars = bars_of("new_york", step, days)
        checks += [(check, Play(programs, work, "new_york", step, chart, bars, (date(2025, 1, 7), False),
                                on_close=True), True, False) for chart in ("W", "2W", "M")]
    together(checks)


def weekend_date(programs, work):
    """A Saturday trades that these hours don't name. If the run is told of it, the chart's week ends with its last bar,
    as in the backtest. If not, the week is over with Friday's, and what comes on the Saturday is in no week of the
    chart: the run says so, and what to do. A requested month has it. On a chart of days it is a day of its own."""
    saturday, live_from, checks = date(2025, 1, 11), (date(2025, 1, 7), False), []
    # The sales at a week's and at a day's close fall on this one.
    days = sorted([*dates("new_york", "20241125"), saturday])

    def untold(step, request):
        every = bars_of("new_york", step, days)
        weekdays = [each for each in every if each[0] != saturday]
        play, other = (Play(programs, work, "new_york", step, "W", bars, live_from, request=request)
                       for bars in (every, weekdays))
        said = play.start()
        assert "bars_in_no_chart_bar: " in said and "(first_day: 2025-01-11, first_time: 09:30)" in said, said
        assert "name such a date with its hours in session_corrections before its week or month is over" in said, said
        (with_it, _), (without_it, trades) = play.backtest(), other.backtest()
        want = [one[:6] + (two[6:] if request == "1M" else one[6:]) for one, two in zip(without_it, with_it)]
        assert len(with_it) == len(without_it) and with_it != without_it, f"NOT COMPARED {play.what}: {with_it}"
        assert request != "1M" or want != without_it, f"NOT COMPARED {play.what}: the request without the Saturday"
        got = seen(play.work / "live.bars")
        same_bars(play, want, got)
        made, trades = ([trade for trade in some if trade[1] <= got[-1][0]]
                        for some in (closed(play.report()["report"]), trades))
        assert made == trades, f"OTHER TRADES {play.what}: backtest without the Saturday {trades}, live {made}"

    for step in ("30", "1D"):
        checks += [(untold, step, request) for request in ("1M", "1W")]
        checks.append((check, Play(programs, work, "new_york", step, "W", bars_of("new_york", step, days), live_from,
                                   [("session_corrections", "20250111=0930-1600")], on_close=True), True, False))
    bars = bars_of("new_york", "30", days[(days.index(saturday) - 2) % 4:])
    checks += [(check, Play(programs, work, "new_york", "30", "D", bars, live_from, on_close=True), True, False),
               (check, Play(programs, work, "new_york", "30", "M", bars, live_from), False, False)]
    together(checks)


def begins_inside(programs, work):
    """A chart bar that opened before the first bar is left out."""
    checks = []
    for step in ("30", "1D"):
        # The bars begin on the second day of the first two, three and five days, those of minutes at noon.
        bars = bars_of("new_york", step, dates("new_york", "20241203"))[5 if step == "30" else 0:]
        checks += [(check, Play(programs, work, "new_york", step, chart, bars)) for chart in LIVE_FROM]
    together(checks)


CASES = {f"bars_{market}": (several_days, market) for market in EVERY_CHART}
CASES.update({f"other_charts_{market}": (other_charts, market) for market in EVERY_CHART})
CASES.update({f"closes_late_{chart}": (closes_late, chart) for chart in ("60", "240", "D")})
CASES.update({case.__name__: (case,) for case in (
    days_off, trading_days, named_late, profile_learns_days_off, restart, quiet_times, closing_prints, requests,
    begins_inside, early_and_late, no_multiple, break_inside_an_hour, time_before_a_print, prints_round_the_clock,
    before_a_weekend, weekend_date)})


if __name__ == "__main__":
    name, *paths = sys.argv[1:]
    with tempfile.TemporaryDirectory(prefix="several-days-") as directory:
        case, *more = CASES[name]
        case(paths, Path(directory), *more)
    print(f"PASS {name}")
