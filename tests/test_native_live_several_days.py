# SPDX-License-Identifier: Apache-2.0
"""A live run on a chart of several days, such as 3D, that comes from shorter bars has the chart bars and the trades
of its backtest: pineforge-live beside pineforge-run over the same bars. The strategy writes down each chart bar on
which it is calculated. Hours, days off and prices are made up. Every weekday trades that a case doesn't leave out."""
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
from test_native_live_declared_settings import DEFAULTS

# The time zone, the hours, the symbol's type, and the parts of a trading day in minutes from its midnight. A part
# that begins below zero opens on the evening before, in front of a Monday in Asia/Taipei on Friday's.
MARKETS = {
    "new_york": ("America/New_York", "0930-1600", "stock", ((570, 960),)),
    "hong_kong": ("Asia/Hong_Kong", "0930-1200,1300-1600", "stock", ((570, 720), (780, 960))),
    "chicago": ("America/Chicago", "1700-1600", "futures", ((-420, 960),)),
    "taipei": ("Asia/Taipei", "1500-0500,0845-1345", "futures", ((-540, 300), (525, 825))),
    "all_days": ("UTC", "24x7", "crypto", ((0, 1440),)),
}
# Where the live run goes on: in the middle of a day, at the turn of the year, behind a close inside a chart bar.
LIVE_FROM = {"2D": (date(2025, 1, 8), True), "3D": (date(2025, 1, 1), False), "5D": (date(2025, 1, 3), False)}


def dates(market, first="20241202", last="20250228", without=()):
    """The dates that trade: weekdays, or every date round the clock."""
    day, end = (datetime.strptime(text, "%Y%m%d").date() for text in (first, last))
    while day <= end:
        if (market == "all_days" or day.weekday() < 5) and f"{day:%Y%m%d}" not in without:
            yield day
        day += timedelta(days=1)


def bars_of(market, step, days, short={}, prints=None):
    """These dates' bars, each with its date. `step` is a number of minutes or 1D, and `short` has the parts of short
    days. With `prints`, the dates that lack one, a day ends with one more bar, stamped at the close itself."""
    zone, parts, bars, count = ZoneInfo(MARKETS[market][0]), MARKETS[market][3], [], 0

    def price(index):
        return round(100 + 15 * math.sin(index / 4), 2)

    def stamp(day, minutes):
        return int((datetime.combine(day, time(), zone) + timedelta(minutes=minutes)).timestamp() * 1000)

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
        if prints is not None and day not in prints:
            last = round(price(count) + 0.25, 2)
            bars.append((day, dict(ts_open=stamp(day, short.get(day, parts)[-1][1]), o=last, h=last, l=last, c=last,
                                   v=0.1)))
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
            record[name] = int(value)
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


def alike(play, trades_inside=True, ledger="ledger.sqlite"):
    """The live run's chart bars and trades are the backtest's. Where the bars end inside a chart bar, the backtest
    alone shows it."""
    want, tested = play.backtest()
    got, made = seen(play.work / "live.bars"), closed(play.report(ledger)["report"])
    for index in range(max(len(got), len(want) - 1)):
        one, other = (bars[index] if index < len(bars) else None for bars in (want, got))
        assert one == other, f"OTHER BARS {play.what}: bar {index} in the backtest {shown(one)}, live {shown(other)}"
    assert len(got) >= 2, f"NOT COMPARED {play.what}: {len(got)} chart bars"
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
    """Charts of minutes, of one day, of weeks and of months, which the runner cuts out of the bars itself."""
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


def trading_days(programs, work):
    """The list of all trading days, which begins a year before the bars and leaves out the days off. These lie in the
    feed: the check of the history goes by session_holidays alone."""
    off = ("20250109", "20250128")
    zone, told = ZoneInfo(MARKETS["new_york"][0]), []
    for index, day in enumerate(dates("new_york", "20231201", without=("20231225", "20240101", *off))):
        for name, hour, minute in (("open", 9, 30), ("close", 16, 0)):
            at = datetime.combine(day, time(hour, minute), zone).timestamp()
            told.append((f"symbol_calendar_{name}:{index}", int(at * 1000)))
    told.append(("symbol_calendar_days", len(told) // 2))
    checks = []
    for step in ("30", "1D"):
        bars = bars_of("new_york", step, dates("new_york", without=off))
        checks += [(check, Play(programs, work, "new_york", step, chart, bars, told=told)) for chart in LIVE_FROM]
    together(checks)


def named_late(programs, work):
    """A day off that nobody named stops the run, and it is named then. Inside a chart bar the run goes on with the
    same ledger. Right behind one that has ended the day comes too late: the refusal says what to do, and a new ledger
    has the backtest's bars."""
    def late(day, goes_on):
        # The chart bars have the 13th and the 14th, or if the 14th is off, the 13th and the 15th.
        bars = bars_of("new_york", "30", dates("new_york", without=(day,)))
        play = Play(programs, work, "new_york", "30", "2D", bars)
        said = play.start(code=1)
        assert f"the first missing bar opens at 2025-01-{day[-2:]} 09:30 (America/New_York)" in said, said
        play.tell([("session_holidays", day)])
        if goes_on:
            return check(play)
        said = play.start(code=1)
        assert ("pineforge-live: native replay state/action count mismatch. If session_holidays or session_corrections "
                "has a new day since the last start, it came too late for this ledger: begin a new one") in said, said
        play.start(ledger="new.sqlite")
        return alike(play, ledger="new.sqlite")

    together([(late, "20250114", True), (late, "20250115", False)])


def restart(programs, work):
    """A run that was stopped twice, each time inside a day and inside a chart bar, ends as one without a stop."""
    def stopped(play):
        play.start(ledger="whole.sqlite")
        for options in (("--max-events", "25"), ("--max-events", "30"), ()):
            play.start(*options)
        assert play.report() == play.report("whole.sqlite"), f"{play.what}: another report behind a stop"
        alike(play)

    bars = bars_of("new_york", "30", dates("new_york"))
    together([(stopped, Play(programs, work, "new_york", "30", chart, bars)) for chart in LIVE_FROM])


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


def begins_inside(programs, work):
    """A chart bar that opened before the first bar is left out."""
    checks = []
    for step in ("30", "1D"):
        # The bars begin on the second day of the first two, three and five days, those of minutes at noon.
        bars = bars_of("new_york", step, dates("new_york", "20241203"))[5 if step == "30" else 0:]
        checks += [(check, Play(programs, work, "new_york", step, chart, bars)) for chart in LIVE_FROM]
    together(checks)


CASES = {f"bars_{market}": (several_days, market) for market in MARKETS}
CASES.update({f"other_charts_{market}": (other_charts, market) for market in MARKETS})
CASES.update({case.__name__: (case,) for case in (days_off, trading_days, named_late, restart, quiet_times,
                                                  closing_prints, requests, begins_inside)})


if __name__ == "__main__":
    name, *paths = sys.argv[1:]
    with tempfile.TemporaryDirectory(prefix="several-days-") as directory:
        case, *more = CASES[name]
        case(paths, Path(directory), *more)
    print(f"PASS {name}")
