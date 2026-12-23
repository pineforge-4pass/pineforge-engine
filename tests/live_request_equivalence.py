#!/usr/bin/env python3
"""Does a live run give what one run over the same bars gives? A line for each compiled strategy.

  python3 tests/live_request_equivalence.py --libraries DIR --bars BARS.csv --period 15 \\
      --names NAMES.txt --jobs 32 --limit 600

Each library DIR/NAME.so runs once over all bars (run_backtest_full). Then it runs live:
strategy_stream_begin with the first bars, strategy_stream_push_bar for every later one,
strategy_stream_end. Both get the chart's bars and nothing else, and every number and text of
the two reports has to be the same, to the last bit. A live run starts after a third of the
bars, one after half of a bar of each period the strategy asks for, one a bar before the end.

The order actions of a live run are what a broker gets. They have to be the entries and exits
of the trades in the run over all bars, each handed out with its own bar and with the same time,
price, units and lot. A later live run has to hand out the same ones as the first, in the same
order, with the same order id and comment.

BARS.csv has a header line and then closed bars of one period without gaps, from a market that
is open round the clock in UTC: opening time in milliseconds, open, high, low, close, volume.
--market FILE says that they come from another market. The file is one that docker/run_json.py
takes with --syminfo: timezone, session, session_holidays, session_corrections, type, currency
and so on. Its bars may pause, and the first line of the output names the days on which they
stand at other times than usual although the file lists no holiday or other session for them.
--from-finer says that BARS.csv has finer bars than --period. The program puts them together to
bars of that period, by the market's hours. The finer bars can also come from a market that is
open round the clock: those outside the hours are left out. That way one file shows other hours
and longer periods. Hours with a comma need the market's own bars.
--feed-finer says so too, but leaves it to the library to put them together: both runs get the
finer bars, a live run one after the other, and one live run also starts inside a bar of the
chart. Where bars are missing within the market's hours, a live run is told before the next one
that nothing traded until then, unless the hours have a comma. Both runs end with a whole bar of
the chart; what the file has behind it is left out. Where a pause follows each bar of the chart,
as the night does on a daily one, a live run finishes the last bar only at its end, and only the
report after it is compared.
NAMES.txt has one name a line; without it every library of the folder runs.

A line has five parts with a tab between them: the name, the verdict, what the run over all
bars did and how many order actions the first live run handed out, where each live run began
with its first difference, and what the strategy asks for. In a difference "expected" is the
run over all bars and "actual" the live run; for "actions" both are live runs. The lines with a
# at the end count the verdicts. The exit code is 0 whatever the strategies do.

--shift-close shows that a difference is found: it moves the last close of the live run by one
price step, and then no strategy may be equal.
"""

import argparse
from array import array
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor, as_completed
import csv
import ctypes
from datetime import datetime, timedelta, timezone
import json
from pathlib import Path
import re
import signal
import subprocess
import sys
from zoneinfo import ZoneInfo

from native_live_equivalence_e2e import Strategy, StreamAction, chart_bar_array, first_difference, scalar

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "scripts"), str(ROOT / "docker")]
from run_strategy import BarC, ReportC  # noqa: E402

# What can't be the same in both runs. The report's hashes of the broker's state count the kind
# of run in as well, but a report has them only on request, and nobody asks for them here.
LEFT_OUT = {
    "phase": "an output event names the kind of run that recorded it",
    "bar_magnifier_not_live": "the warning that a live run works without the bar magnifier",
}

DAY = timedelta(days=1)
PERIOD = re.compile(r"(\d*)([SDWM]?)")

# The field that says when a row of the report came about.
ROW_TIME = {"closed_trades": "exit_time", "terminal_trades": "exit_time", "equity_curve": "time_ms",
            "trace": "timestamp", "events": "bar_open_ms", "bar_times": "open_ms",
            "entries": "timestamp_ms", "exits": "timestamp_ms", "actions": "timestamp_ms"}

# What a trade tells about the order actions that made it. An id and a comment aren't among it:
# a trade that strategy.close closed names the entry, and the action names the closing order.
FILL = ("timestamp_ms", "bar_index", "after_bar", "is_long", "price", "quantity", "entry_incarnation")

RECEIPT = ([ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t),
            ctypes.c_char_p, ctypes.c_size_t], ctypes.c_int)
TRADE_TEXTS = ("entry_id", "entry_comment", "exit_id", "exit_comment")
FUNCTIONS = {
    "strategy_capabilities_receipt": RECEIPT,
    "strategy_confirmed_bar_receipt": RECEIPT,
    "strategy_set_trace_enabled": ([ctypes.c_void_p, ctypes.c_int], None),
    "strategy_get_last_error_code": ([ctypes.c_void_p], ctypes.c_char_p),
    "strategy_get_run_warnings": ([ctypes.c_void_p], ctypes.c_char_p),
    "strategy_closed_trade_close_cause": ([ctypes.c_void_p, ctypes.c_int], ctypes.c_int),
    **{"strategy_closed_trade_" + name: ([ctypes.c_void_p, ctypes.c_int], ctypes.c_char_p)
       for name in TRADE_TEXTS},
}


class Refused(Exception):
    """A run the library doesn't take, in the library's words."""


class Stopped(Exception):
    """A live run that broke off on bars the other run went through, in the library's words."""


def decoded(text):
    return (text or b"").decode("utf-8", "backslashreplace")


def time_of_day(text):
    """The one at the start of a text such as 0930-1600."""
    return timedelta(hours=int(text[:2]), minutes=int(text[2:4]))


def trading_hours(session):
    """Each part of the hours by its opening and its length, without an extended open or close."""
    return [(time_of_day(opens), (time_of_day(closes) - time_of_day(opens)) % DAY or DAY)
            for opens, closes in re.findall(r"(?:^|[,US])(\d{4})-(\d{4})", session)]


class Market:
    """When the chart's market trades: round the clock in UTC, or as a --market file says."""

    def __init__(self, file=None):
        self.file = file
        facts = json.loads(file.read_text()) if file else {}
        self.facts = facts.get("syminfo", facts)
        self.zone = ZoneInfo(self.facts.get("timezone") or "UTC")
        session = self.facts.get("session") or ""
        # Bars are counted from the session's opening, and anew after a pause that no U joins.
        self.openings = [time_of_day(hours) for hours in re.split("[,S]", session)
                         if hours[:4].isdigit()] or [timedelta()]
        self.windows = trading_hours(session)
        self.length = max(((opens - self.openings[0]) % DAY + length for opens, length in self.windows),
                          default=DAY)
        self.night_apart = "," in session
        # The hours of each listed day; a day off has none.
        self.listed = {**{date: [] for date in self.facts.get("session_holidays", [])},
                       **{date: trading_hours(hours) for date, hours in self.facts.get("session_corrections", [])}}

    def local(self, time):
        return datetime.fromtimestamp(time / 1000, self.zone).replace(tzinfo=None)

    def opened(self, moment, openings):
        """The last of these openings before a moment."""
        midnight = moment.replace(hour=0, minute=0, second=0, microsecond=0)
        return max(opening for clock in openings
                   for opening in (midnight + clock, midnight + clock - timedelta(days=1))
                   if opening <= moment)

    def date(self, moment):
        """The date under which a moment trades: the one on which its session day closes. A night that
        a comma sets apart belongs to the next weekday."""
        opened = self.opened(moment, self.openings[:1])
        date = (opened + self.length - timedelta(milliseconds=1)).date()
        while self.night_apart and date > opened.date() and date.weekday() > 4:
            date += timedelta(days=1)
        return date

    def trades(self, moment):
        """Whether the market is open, Monday to Friday by its hours. On a listed day, and in hours with a
        comma, the bars themselves say it."""
        date = self.date(moment)
        if not self.windows or self.night_apart or int(f"{date:%Y%m%d}") in self.listed:
            return True
        return self.due(moment)

    def due(self, moment):
        """Whether the hours say that the market is open, on a listed day that day's own."""
        date = self.date(moment)
        hours = self.listed.get(int(f"{date:%Y%m%d}"), self.windows if date.weekday() < 5 else [])
        return not self.windows or any(moment - self.opened(moment, [opens]) < length for opens, length in hours)

    def missing(self, end, opens):
        """Whether the market was open between the end of a bar and the opening of the next, by its hours.
        Hours with a comma never say so: they don't tell which evening belongs to a Monday."""
        if end >= opens or self.night_apart:
            return False
        closed, opened = self.local(end), self.local(opens)
        midnight = closed.replace(hour=0, minute=0, second=0, microsecond=0)
        # A market that is closed at the bar's end can only have been open after an opening in between.
        clocks = {clock for hours in (self.windows, *self.listed.values()) for clock, _ in hours}
        openings = (midnight + day * DAY + clock for day in range((opened - midnight).days + 1) for clock in clocks)
        return self.due(closed) or any(closed < opening < opened and self.due(opening) for opening in openings)


class Library(Strategy):
    """A compiled strategy as it ships, without the test observer, and its whole report."""

    def __init__(self, path, market):
        super().__init__(path, BarC, ReportC, observed=False)
        for name, (arguments, result) in FUNCTIONS.items():
            function = getattr(self.library, name)
            function.argtypes = arguments
            function.restype = result
        self.market = market
        self.records = hasattr(self.library, "strategy_outputs_api_version")
        if self.records:
            import run_json
            run_json._bind_outputs(self.library)
            self.event_type = run_json.OutputEventC

    def create(self):
        handle = self.create_on_market() if self.market.file else super().create()
        self.library.strategy_set_trace_enabled(handle, 1)
        if self.records:
            self.check(self.library.strategy_outputs_set_enabled(handle, 1))
        return handle

    def create_on_market(self):
        """A strategy with the facts of the --market file; what it leaves out stays the library's own."""
        import run_json
        library, facts = run_json.load_strategy(self.path), self.market.facts
        handle = library.strategy_create(None)
        run_json.apply_syminfo(library, handle, self.market.file)
        for name in ("type", "currency"):
            if name in facts:
                self.check(library.strategy_set_syminfo_string(handle, name.encode(), facts[name].encode()))
        library.strategy_set_chart_timezone(handle, self.market.zone.key.encode())
        return handle

    def receipt(self, name):
        handle = self.create()
        try:
            return self.read_receipt(handle, getattr(self.library, name))
        finally:
            self.library.strategy_free(handle)

    def read_receipt(self, handle, read):
        size = ctypes.c_size_t()
        read(handle, None, 0, ctypes.byref(size), None, 0)
        text = ctypes.create_string_buffer(size.value)
        self.check(read(handle, text, size.value, ctypes.byref(size), None, 0))
        return json.loads(text.value)

    def registered_periods(self, bars, periods):
        """The period of each request of the confirmed-bar receipt in a live run that has begun, None where
        the script works it out on each bar. Only a library whose script leaves one to the run tells them."""
        read = getattr(self.library, "strategy_requested_periods_receipt", None)
        if read is None:
            return []
        read.argtypes, read.restype = RECEIPT
        handle = self.create()
        try:
            self.require(handle, self.library.strategy_stream_begin(
                handle, bars, len(bars) // 3, *periods), Refused)
            return self.read_receipt(handle, read)["periods"]
        finally:
            self.library.strategy_free(handle)

    def snapshot(self, handle, report):
        parts = super().snapshot(handle, report)
        for index, trade in enumerate(parts["closed_trades"] + parts["terminal_trades"]):
            for name in TRADE_TEXTS:
                trade[name] = decoded(getattr(self.library, "strategy_closed_trade_" + name)(handle, index))
            trade["close_cause"] = self.library.strategy_closed_trade_close_cause(handle, index)
            trade["entry_incarnation"] = self.library.strategy_closed_trade_entry_incarnation(handle, index)
        parts["security_diag"] = [scalar(row) for row in report.security_diag[:report.security_diag_len]]
        parts["trace"] = [scalar(row) for row in report.trace[:report.trace_len]]
        parts["trace_names"] = [decoded(name) for name in report.trace_names[:report.trace_names_len]]
        parts["warnings"] = [row for row in json.loads(self.library.strategy_get_run_warnings(handle))
                             if row["code"] not in LEFT_OUT]
        if self.records:
            parts.update(self.outputs(handle))
        return parts

    def outputs(self, handle):
        """What the strategy plots, a column of raw numbers for each value, and what it signals."""
        library, written = self.library, ctypes.c_int64()
        count = library.strategy_outputs_bars_len(handle)
        opens, closes = (ctypes.c_int64 * count)(), (ctypes.c_int64 * count)()
        self.check(library.strategy_outputs_bar_times_copy(
            handle, 0, opens, closes, count, ctypes.byref(written)))
        parts = {"bar_times": [{"open_ms": opened, "close_ms": closed}
                               for opened, closed in zip(opens, closes)]}
        for slot in range(library.strategy_outputs_series_count(handle)):
            values = (ctypes.c_double * count)()
            self.check(library.strategy_outputs_series_copy(
                handle, slot, 0, values, count, ctypes.byref(written)))
            parts[f"plotted {slot}"] = bytes(values)
        constants = (ctypes.c_double * library.strategy_outputs_constants_copy(handle, None, 0))()
        library.strategy_outputs_constants_copy(handle, constants, len(constants))
        parts["constants"] = [scalar(value) for value in constants]
        parts["events"] = []
        for index in range(library.strategy_outputs_events_len(handle)):
            event = self.event_type()
            self.check(library.strategy_outputs_event_get(
                handle, index, ctypes.byref(event), ctypes.sizeof(event)))
            row = {name: value for name, value in scalar(event).items() if name not in LEFT_OUT}
            parts["events"].append({**row, "message": decoded(row["message"])})
        return parts

    def require(self, handle, result, failure):
        """Raise `failure` with the library's words if the call or its run failed."""
        code = self.library.strategy_get_last_error_code(handle)
        if result != 0 or code:
            raise failure(f"{decoded(code)}: {decoded(self.library.strategy_get_last_error(handle))}")

    def whole(self, bars, periods):
        """The report of one run over all bars. The periods are the bars' own and the chart's."""
        handle, report = self.create(), ReportC()
        try:
            self.library.run_backtest_full(handle, bars, len(bars), *periods, 0, 4, 3,
                                           ctypes.byref(report))
            self.require(handle, 0, Refused)
            return self.snapshot(handle, report)
        finally:
            self.library.report_free(ctypes.byref(report))
            self.library.strategy_free(handle)

    def order_actions(self, handle, before):
        """What a live run hands out after a step, for a broker; the library lets go of it then. `before`
        says how many bars of the chart were finished ahead of the step."""
        rows, last = [], self.library.strategy_script_bars_processed(handle) - 1
        for index in range(self.library.strategy_stream_order_actions_len(handle)):
            action = StreamAction()
            self.check(self.library.strategy_stream_order_action_get(handle, index, ctypes.byref(action)))
            row = scalar(action)
            del row["sequence"]  # It counts from the beginning of its own live run.
            # From finer bars a step can finish two bars of the chart, or none. An action that belongs to
            # neither shows the nearest one.
            rows.append({**row, "order_id": decoded(row["order_id"]), "comment": decoded(row["comment"]),
                         "after_bar": max(before, min(row["bar_index"], last))})
        if rows:
            self.library.strategy_stream_order_actions_clear(handle)
        return rows

    def live(self, bars, place, periods, gaps):
        """One live run: how many bars of the chart were finished when it began, and then its report with its
        order actions, first as a live runner reads it and then after the run's end."""
        handle, actions, finished = self.create(), [], self.library.strategy_script_bars_processed
        try:
            self.require(handle, self.library.strategy_stream_begin(handle, bars, place, *periods), Refused)
            yield finished(handle)
            for index in range(place, len(bars)):
                before = finished(handle)
                if index in gaps:
                    self.require(handle, self.library.strategy_stream_advance_time(
                        handle, bars[index].timestamp), Stopped)
                self.require(handle, self.library.strategy_stream_push_bar(
                    handle, ctypes.byref(bars[index])), Stopped)
                actions += self.order_actions(handle, before)
            yield "before the end", {**self.read_report(handle), "actions": actions}
            before = finished(handle)
            self.require(handle, self.library.strategy_stream_end(handle, 0), Stopped)
            actions += self.order_actions(handle, before)
            yield "after the end", {**self.read_report(handle), "actions": actions}
        finally:
            self.library.strategy_free(handle)


def requested_bar(time, period, market):
    """What names the bar of this period that holds a time: the same for every moment in it."""
    count, unit = PERIOD.fullmatch(period).groups()
    count = int(count or 1)
    moment = market.local(time)
    date = market.date(moment)
    if unit == "M":
        return date.year, (date.month - 1) // count
    if unit == "W":
        return (date.toordinal() - 1) // (7 * count)
    if unit == "D":
        return date.year, (date.timetuple().tm_yday - 1) // count
    opened = market.opened(moment, market.openings)
    return opened, (moment - opened) // timedelta(seconds=count if unit else 60 * count)


def half(times, period, market):
    """The place after half of that bar of the period that holds the middle of the tape."""
    first = last = len(times) // 2
    middle = requested_bar(times[first], period, market)
    while first > 0 and requested_bar(times[first - 1], period, market) == middle:
        first -= 1
    while last < len(times) and requested_bar(times[last], period, market) == middle:
        last += 1
    return (first + last) // 2


def places(times, periods, market):
    """The first bar of each live run. A run breaks first where it begins inside a requested bar."""
    halves = {f"half of {period}": half(times, period, market) for period in sorted(periods)}
    return {"a third": len(times) // 3, **halves, "a bar before the end": len(times) - 1}


def unlisted_days(times, market):
    """The days with bars at other times than most of these weekdays, without a word in the file."""
    clocks = defaultdict(list)
    for time in times:
        moment = market.local(time)
        clocks[market.date(moment)].append(moment.time())
    first, last = min(clocks), max(clocks)
    days = [first + timedelta(days=count) for count in range(1, (last - first).days)]
    usual = defaultdict(Counter)
    for day in days:
        usual[day.weekday()][tuple(clocks.get(day, ()))] += 1
    return [day for day in days if int(f"{day:%Y%m%d}") not in market.listed
            and tuple(clocks.get(day, ())) != usual[day.weekday()].most_common(1)[0][0]]


def period_of(request, chart):
    """The period that a live run registered or that the request names, None if the script works it out."""
    registered = request.get("registered")
    text = str(request["timeframe"]) if registered is None else registered
    if text in ("", "timeframe.period"):
        return chart
    return text if PERIOD.fullmatch(text) else None


def fills(report, place):
    """The entries and exits from this place on, as the trades of a run over all bars tell them."""
    def fill(leg, trade, units):
        bar = trade[leg + "_bar_index"]
        return dict(zip(FILL, (trade[leg + "_time"], bar, bar, trade["is_long"], trade[leg + "_price"],
                               units, trade["entry_incarnation"])))

    lots = defaultdict(list)
    for trade in report["closed_trades"] + report["terminal_trades"]:
        lots[trade["entry_incarnation"]].append(trade)
    # The library counts units in steps of 0.00000001. A lot that was closed in parts is their sum.
    rows = {"entries": [fill("entry", parts[0], parts[0]["qty"] if len(parts) == 1 else
                             sum(round(part["qty"] * 1e8) for part in parts) * 1e-8)
                        for _, parts in sorted(lots.items())],
            "exits": [fill("exit", trade, trade["qty"]) for trade in report["closed_trades"]]}
    return {leg: [row for row in told if row["bar_index"] >= place] for leg, told in rows.items()}


def handed_out(actions):
    """The entries and exits among the order actions of a live run, the entries in the order of their lots."""
    rows = {leg: [{name: action[name] for name in FILL} for action in actions if action["is_entry"] == entry]
            for leg, entry in (("entries", 1), ("exits", 0))}
    rows["entries"].sort(key=lambda row: row["entry_incarnation"])
    return rows


def row_time(part, difference, whole, live):
    """When the row of a difference came about, or None for a number of the whole run."""
    rows = "bar_times" if part.startswith("plotted") else part
    if rows not in ROW_TIME:
        return None
    at = re.match(r"[^\[]*\[(\d+)\]\.?(\w*)", difference["path"])
    index = int(at[1]) if at else min(difference["expected_length"], difference["actual_length"])
    row = max(whole[rows], live[rows], key=len)[index]
    from_entry = rows.endswith("trades") and (not at or at[2].startswith("entry_"))
    return row["entry_time" if from_entry else ROW_TIME[rows]]


def differences(whole, live):
    """The first difference of each part of two reports, by time; what has no time comes last."""
    found = []
    for part, expected in whole.items():
        actual = live[part]
        if isinstance(expected, bytes):
            if expected == actual:
                continue
            expected, actual = ([scalar(value) for value in array("d", column)]
                                for column in (expected, actual))
        difference = first_difference(expected, actual, part)
        if difference:
            found.append((row_time(part, difference, whole, live), difference))
    found.sort(key=lambda row: (row[0] is None, row[0] or 0))
    return [{"time": time and datetime.fromtimestamp(time / 1000, timezone.utc).isoformat(), **difference}
            for time, difference in found]


def shifted(bars):
    """The same bars with the last close one price step higher."""
    bars = type(bars).from_buffer_copy(bars)
    bars[-1].close += 0.01
    bars[-1].high = max(bars[-1].high, bars[-1].close)
    return bars


def read_bars(path, market):
    with path.open(newline="") as file:
        lines = csv.reader(file)
        next(lines)
        rows = [dict(zip(("timestamp", "open", "high", "low", "close", "volume"), line)) for line in lines]
    times = [int(row["timestamp"]) for row in rows]
    steps = {later - earlier for earlier, later in zip(times, times[1:])}
    if min(steps, default=0) <= 0 or len(steps) > 1 and not market.file:
        raise SystemExit(f"{path}: the bars have to follow each other without a gap")
    return rows


def put_together(rows, period, market):
    """The bars of a period from finer ones, by the market's hours."""
    bars = defaultdict(list)
    for row in rows:
        time = int(row["timestamp"])
        if market.trades(market.local(time)):
            bars[requested_bar(time, period, market)].append(row)
    # The file can begin inside the first one.
    return [{**parts[0], "high": max((part["high"] for part in parts), key=float),
             "low": min((part["low"] for part in parts), key=float), "close": parts[-1]["close"],
             "volume": sum(float(part["volume"]) for part in parts)} for parts in list(bars.values())[1:]]


def handed_in(rows, period, market):
    """What both runs get with --feed-finer: the finer bars and their period, the places before which bars
    are missing, and whether only the end of a live run finishes the last bar of the chart."""
    rows = [row for row in rows if market.trades(market.local(int(row["timestamp"])))]
    times = [int(row["timestamp"]) for row in rows]
    steps = Counter(later - earlier for earlier, later in zip(times, times[1:]))
    width = max(steps, key=steps.get, default=0)
    gaps = {place for place in range(1, len(times)) if market.missing(times[place - 1] + width, times[place])}
    bars = [requested_bar(time, period, market) for time in times]
    ends = [place for place in range(1, len(times)) if bars[place] != bars[place - 1] and place not in gaps]
    if not ends:
        raise SystemExit(f"the file has no whole bar of the period {period}")
    # A bar of the chart that the next one follows at once is finished by its own last row.
    at_once = [place for place in ends if times[place] == times[place - 1] + width]
    end = (at_once or ends)[-1]
    unit, letter = next(pair for pair in ((86400000, "D"), (60000, ""), (1000, "S")) if width % pair[0] == 0)
    return rows[:end], f"{width // unit}{letter}", {place for place in gaps if place < end}, not at_once


def examine(library, bars, given, chart, gaps, waits, shift):
    """What a strategy asks for, what its run over all bars did, and where each live run parts from it."""
    times, both = [bar.timestamp for bar in bars], (given.encode(), chart.encode())
    receipt = library.receipt("strategy_capabilities_receipt")
    requests = library.receipt("strategy_confirmed_bar_receipt")["requests"]
    try:
        for request, period in zip(requests, library.registered_periods(bars, both)):
            request["registered"] = period
    except Refused:
        pass  # The runs below are refused, too, and give the words.
    requests += [request for request in receipt["requests"] if request["feed"] in ("recorded", "unpinned")]
    for request in requests:
        yield "request", {"period": period_of(request, chart) or "worked out by the script",
                          "gaps": request["gaps"],
                          "text": " ".join(f"{name}={request.get(name)}" for name in (
                              "function", "timeframe", "gaps", "lookahead", "expression", "feed", "heikinashi"))}
    for name in receipt["unresolved"]:
        yield "need", name
    for name, value in {**receipt["declarations"], **receipt["requirements"]}.items():
        if value is True and name not in ("timeframe_gaps", "dynamic_requests"):
            yield "need", name
    try:
        whole = library.whole(bars, both)
        yield "trades", len(whole["closed_trades"])
        yield "plotted", sum(part.startswith("plotted") for part in whole)
        # A period nobody knows before the run counts as an hour.
        periods = {period_of(request, chart) or "60" for request in requests}
        if given != chart or not periods:
            periods.add(chart)
        live_bars = shifted(bars) if shift else bars
        earlier = None
        for name, place in places(times, periods, library.market).items():
            found = []
            try:
                live = library.live(live_bars, place, both, gaps)
                began = next(live)
                expected = {**whole, **fills(whole, began)}
                if earlier is not None:
                    expected["actions"] = [action for action in earlier if action["bar_index"] >= began]
                for reading, report in live:
                    actions = report["actions"]
                    if waits and reading == "before the end":
                        continue
                    first, *others = differences(expected, {**report, **handed_out(actions)}) or [None]
                    if first:
                        found.append({"read": reading, **first, "also": [other["path"] for other in others]})
                if earlier is None:
                    earlier = actions
                    yield "actions", len(actions)
            except Stopped as words:
                found.append({"path": "stopped", "expected": None, "actual": str(words)})
            yield "run", {"place": f"{name}@{place}", "found": found}
    except Refused as words:
        yield "refused", str(words)


def judge(name, limit):
    """Examine one strategy in a process of its own; the verdict, its requests and its line."""
    try:
        child = subprocess.run([sys.executable, __file__, *sys.argv[1:], "--strategy", name],
                               capture_output=True, timeout=limit)
        output, status = child.stdout, child.returncode
    except subprocess.TimeoutExpired as late:
        output, status = late.stdout or b"", None
    seen = defaultdict(list)
    for line in output.split(b"\n")[:-1]:
        kind, value = json.loads(line)
        seen[kind].append(value)
    words = seen["refused"]
    if status is None:
        verdict = "too long"
    elif status != 0:
        verdict = "crashed"
        words = [signal.Signals(-status).name if status < 0 else f"exit code {status}",
                 *decoded(child.stderr).splitlines()[-1:]]
    elif words:
        verdict = "refused"
    else:
        verdict = "equal" if seen["trades"][0] else "equal without a trade"
    if any(run["found"] for run in seen["run"]):
        verdict = "different"
    did = " ".join(f"{kind}={count}" for kind in ("trades", "plotted", "actions") for count in seen[kind])
    runs = [f"{run['place']} {' '.join(map(json.dumps, run['found'])) or 'equal'}" for run in seen["run"]]
    asks = [request["text"] for request in seen["request"]] + seen["need"]
    parts = (name, verdict, did, "; ".join(runs + words), "; ".join(asks))
    return verdict, seen["request"], "\t".join(" ".join(part.split()) for part in parts)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--libraries", type=Path, required=True)
    parser.add_argument("--bars", type=Path, required=True)
    parser.add_argument("--period", required=True)
    parser.add_argument("--market", type=Path)
    finer = parser.add_mutually_exclusive_group()
    finer.add_argument("--from-finer", action="store_true")
    finer.add_argument("--feed-finer", action="store_true")
    parser.add_argument("--names", type=Path)
    parser.add_argument("--jobs", type=int, default=1)
    parser.add_argument("--limit", type=float, default=600, help="seconds for each strategy")
    parser.add_argument("--shift-close", action="store_true")
    parser.add_argument("--strategy", help=argparse.SUPPRESS)
    arguments = parser.parse_args()
    market = Market(arguments.market)
    rows = read_bars(arguments.bars, market)  # A tape with a gap ends the program here, not every strategy.
    given, gaps, waits = arguments.period, (), False
    if arguments.from_finer:
        rows = put_together(rows, arguments.period, market)
    if arguments.feed_finer:
        rows, given, gaps, waits = handed_in(rows, arguments.period, market)
    if arguments.strategy:
        library = Library(arguments.libraries / f"{arguments.strategy}.so", market)
        bars = chart_bar_array(library, rows)
        for record in examine(library, bars, given, arguments.period, gaps, waits, arguments.shift_close):
            print(json.dumps(record), flush=True)
        return
    names = ([name.removesuffix(".so") for name in arguments.names.read_text().split()] if arguments.names
             else sorted(path.stem for path in arguments.libraries.glob("*.so")))
    if not names:
        raise SystemExit("no strategy to run")
    if market.file:
        days = unlisted_days([int(row["timestamp"]) for row in rows], market)
        print(f"# {len(days)} days with other bars than usual that the market file doesn't list:",
              *days[:20], flush=True)
    counts = defaultdict(Counter)
    with ThreadPoolExecutor(arguments.jobs) as pool:
        for done in as_completed([pool.submit(judge, name, arguments.limit) for name in names]):
            verdict, requests, line = done.result()
            print(line, flush=True)
            for group in {"all strategies", *(f"{kind} {request[kind]}" for request in requests
                                              for kind in ("period", "gaps"))}:
                counts[group][verdict] += 1
    for group, verdicts in sorted(counts.items()):
        print(f"# {group}: " + ", ".join(f"{count} {verdict}" for verdict, count in verdicts.most_common()),
              flush=True)


if __name__ == "__main__":
    main()
