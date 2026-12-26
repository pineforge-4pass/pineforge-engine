"""Chart-clock warmup, confirmed bars and minute/chart tick-boundary proofs."""
import argparse
from contextlib import contextmanager
from datetime import datetime, timedelta
import hashlib
import json
import math
import os
from pathlib import Path
import sqlite3
import subprocess
import tempfile
import time
from zoneinfo import ZoneInfo

from native_live_report_e2e import action_key, equal, write_csv


def checked(command):
    result = subprocess.run(list(map(str, command)), text=True, capture_output=True)
    assert result.returncode == 0, (command, result.returncode, result.stdout, result.stderr)
    return json.loads(result.stdout)


# expectation corrected: before its first new input a run names the open lots (runner/README.md, "Warmup and
# feeds"), and a run that is not saved says why (runner/README.md, "The saved state"). These lines are
# notices, not refusals.
NOTICE = "pineforge-live: notice: "


def require_refusal(result, prefix):
    errors = [line for line in result.stderr.splitlines()
              if line.startswith("pineforge-live: ") and not line.startswith("pineforge-live: warning: ")
              and not line.startswith(NOTICE)]
    assert result.returncode == 1 and len(errors) == 1 and errors[0].startswith(prefix), result.stderr


def chart_rows(timeframe, session=False, timezone="UTC"):
    starts = []
    zone = ZoneInfo("America/New_York" if session else timezone)
    if session:
        # A 15-minute day has 26 bars. A minute day has 20, so that the warmup crosses the weekend there too.
        minutes, count = (1, 20) if timeframe == "1" else (15, 26)
        day = datetime(2025, 3, 7, 9, 30, tzinfo=zone)
        while len(starts) < 96:
            if day.weekday() < 5:
                starts.extend(int((day + timedelta(minutes=minutes * index)).timestamp() * 1000)
                              for index in range(count))
            day += timedelta(days=1)
    elif timeframe in ("D", "W"):
        day = datetime(2025, 3, 3, tzinfo=zone)
        starts = [int((day + timedelta(days=index * (7 if timeframe == "W" else 1))).timestamp() * 1000)
                  for index in range(96)]
    else:
        starts = [1735689600000 + index * int(timeframe) * 60000 for index in range(96)]
    rows = []
    for index, stamp in enumerate(starts[:96]):
        opening = round(100 + 15 * math.sin(index / 4), 2)
        close = round(100 + 15 * math.sin((index + 1) / 4), 2)
        rows.append(dict(ts_open=stamp, o=opening, h=max(opening, close) + 2,
                         l=min(opening, close) - 2, c=close, v=4))
    return rows


def config_for(timeframe, session=False, timezone="UTC"):
    hours = "0930-0950:23456" if timeframe == "1" else "0930-1600:23456"
    return dict(symbol="TEST:EXAMPLE", script_tf=timeframe,
                timezone="America/New_York" if session else timezone,
                chart_timezone="UTC", session=hours if session else "24x7",
                syminfo=[["mintick", "0.25"], ["pointvalue", "2.5"], ["qty_step", "0.001"]],
                inputs=[], overrides=[["commission_value", "0.1"], ["slippage", "1"]])


def config_args(config):
    result = ["--symbol", config["symbol"], "--script-tf", config["script_tf"],
              "--timezone", config["timezone"], "--chart-timezone", config["chart_timezone"],
              "--session", config["session"]]
    for key in ("syminfo", "inputs", "overrides"):
        flag = {"inputs": "--input", "overrides": "--override", "syminfo": "--syminfo"}[key]
        for name, value in config[key]:
            result += [flag, f"{name}={value}"]
    return result


# Finer bars that make chart bars: their timeframe, and how many make one.
FINER = {"15": ("5", 3), "D": ("480", 3), "W": ("D", 7)}


def of_chart_bars(report):
    """What a report has of the chart's bars alone. The rest of it counts the bars of the feed and values an open
    position at each of them."""
    return dict(script_bars_processed=report["script_bars_processed"], equity_curve=report["equity_curve"],
                trades=[trade for trade in report["trades"] if not trade["open_at_end"]])


def finer_rows(rows, timeframe):
    """Of each chart bar's parts the first has the open and the high, the second the low, the last the close."""
    count = FINER[timeframe][1]
    duration = {"D": 86400000, "W": 604800000}.get(timeframe) or int(timeframe) * 60000
    result = []
    for bar in rows:
        opening, high, low, close = (bar[name] for name in ("o", "h", "l", "c"))
        parts = [(opening, high, opening, high, 1), (high, high, low, low, 1),
                 *[(low, low, low, low, 0)] * (count - 3), (low, close, low, close, 2)]
        result += [dict(ts_open=bar["ts_open"] + index * duration // count, o=o, h=h, l=l, c=c,
                        v=None if bar["v"] is None else v)
                   for index, (o, h, l, c, v) in enumerate(parts)]
    return result


def tick_events(rows, timeframe, minute_boundaries):
    events = []
    sequence = 1
    for bar in rows:
        stamp = bar["ts_open"]
        duration = {"D": 86400000, "W": 604800000}.get(timeframe)
        if duration is None:
            duration = int(timeframe) * 60000
        path = (bar["o"], bar["h"], bar["l"], bar["c"])
        offsets = (0, duration // 3, 2 * duration // 3, duration - 1)
        pending = [dict(type="tick", ts=stamp + offset, seq=sequence + index, price=price, qty=1)
                   for index, (offset, price) in enumerate(zip(offsets, path))]
        sequence += 4
        boundaries = range(60000, duration + 1, 60000) if minute_boundaries else (duration,)
        pending += [dict(type="time", ts=stamp + offset) for offset in boundaries]
        events += sorted(pending, key=lambda event: (event["ts"], event["type"] != "time"))
    return events


def write_events(path, events):
    frames = events
    if len(events) > 512 and any(event["type"] != "bar" for event in events):
        frames = [dict(type="batch", events=events[offset:offset + 256])
                  for offset in range(0, len(events), 256)]
    path.write_text("".join(json.dumps(frame) + "\n" for frame in frames))


def actions(path):
    return [json.loads(line) for line in path.read_text().splitlines()]


def oracle_command(oracle, library, csv, config_path, action_path, timeframe, input_tf=None):
    return [oracle, library, csv, timeframe, action_path, "--input-tf", input_tf or timeframe,
            "--distribution", "3", "--config", config_path, "--calendar-check"]


def prove(root, runner, oracle, library, timeframe, session, engine_only, split=24):
    rows = chart_rows(timeframe, session)
    config = config_for(timeframe, session)
    config_path = root / "config.json"
    config_path.write_text(json.dumps(config))
    full, warmup, feed = (root / name for name in ("full.csv", "warmup.csv", "feed.jsonl"))
    write_csv(full, rows)
    write_csv(warmup, rows[:split])
    batch_actions = root / "batch-actions.jsonl"
    batch = checked(oracle_command(oracle, library, full, config_path, batch_actions, timeframe))
    (root / "batch-report.json").write_text(json.dumps(batch))
    print(f"INPUT-N batch input={timeframe} script={timeframe}: calendar accepted; "
          f"ENDPOINTS=3; trades={batch['trades_len']}", flush=True)
    assert batch["trades_len"] > 0, (timeframe, "vacuous chart reference")
    modes = [("bars", False), ("ticks", False)]
    if timeframe not in ("D", "W"):
        modes += [("ticks", True)]
    for mode, minute_boundaries in modes:
        events = ([dict(type="bar", bar=bar) for bar in rows[split:]] if mode == "bars" else
                  tick_events(rows[split:], timeframe, minute_boundaries))
        write_events(feed, events)
        direct_actions = root / "direct-actions.jsonl"
        direct = checked(oracle_command(oracle, library, warmup, config_path, direct_actions, timeframe)
                         + ["--stream-feed", feed])
        (root / f"direct-{mode}-{minute_boundaries}.json").write_text(json.dumps(direct))
        if mode == "bars":
            equal(batch, direct, "chart batch/direct stream")
            equal([action_key(row) for row in actions(batch_actions)],
                  [action_key(row) for row in actions(direct_actions)], "chart physical actions")
        drift = "none"
        try:
            equal(batch, direct)
        except AssertionError as error:
            drift = "print-path (" + str(error.args[0][0]) + ")"
        print(f"INPUT-N engine script={timeframe} session={session} mode={mode} "
              f"minute_boundaries={minute_boundaries}: accepted; chart drift={drift}", flush=True)
        if engine_only:
            continue
        input_tfs = [None, timeframe]
        if mode == "bars" and timeframe in FINER:
            input_tfs.append(FINER[timeframe][0])
        for input_tf in input_tfs:
            ledger = root / f"{timeframe}-{session}-{mode}-{minute_boundaries}-{input_tf}.sqlite"
            history, live, wanted, wanted_actions, cut = warmup, feed, direct, direct_actions, split
            if input_tf not in (None, timeframe):
                # The same chart bars in parts. The warmup ends inside one, and so do the first 7 events. The strategy
                # joins the parts.
                # expectation corrected: the whole report of a stream of chart bars -> that of a stream of the parts,
                # with the chart bars and the trades of the other, because "The strategy gets the finer bars
                # themselves and joins them" (runner/README.md, "Finer bars").
                # An action has the number of the first part of its chart bar. The one that the warmup leaves open is
                # calculated live.
                parts, cut = finer_rows(rows, timeframe), split * FINER[timeframe][1]
                history, live, wanted_actions = (root / f"finer{name}" for name in (".csv", ".jsonl", "-actions.jsonl"))
                write_csv(history, parts[:cut + 1])
                write_events(live, [dict(type="bar", bar=bar) for bar in parts[cut + 1:]])
                wanted = checked(oracle_command(oracle, library, history, config_path, wanted_actions, timeframe,
                                                input_tf) + ["--stream-feed", live])
                equal(of_chart_bars(direct), of_chart_bars(wanted), "chart bars whole/in parts")
            command = [runner, "run", "--strategy", library, "--warmup", history, "--feed", live,
                       "--ledger", ledger, "--mode", mode] + config_args(config)
            if input_tf:
                command += ["--input-tf", input_tf]
            if mode == "bars" and timeframe == "15" and not session and input_tf != timeframe:
                checked(command + ["--max-events", "7"])
                with sqlite3.connect(ledger) as database:
                    assert database.execute("SELECT COUNT(*) FROM inputs").fetchone()[0] == 7
            checked(command)
            report = checked([runner, "report", "--ledger", ledger])
            equal(wanted, report["report"], "chart runner/direct stream")
            with sqlite3.connect(ledger) as database:
                actual = [json.loads(row[0]) for row in database.execute("SELECT payload FROM events ORDER BY ordinal")]
            expected = [row for row in actions(wanted_actions) if row["origin_input_index"] >= cut]
            assert expected and actual, "vacuous live actions"
            equal([action_key(row) for row in expected], [action_key(row) for row in actual], "live actions")
            checked(command)
            equal(report, checked([runner, "report", "--ledger", ledger]), "recovery")
        print(f"CHART runner script={timeframe} mode={mode}: report/actions BITWISE IDENTICAL; replay IDENTICAL", flush=True)


def refusals(root, runner, oracle, library):
    warmup, feed = root / "refusal.csv", root / "empty.jsonl"
    write_csv(warmup, chart_rows("15")[:24])
    feed.write_text("")
    base = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed,
            "--script-tf", "15", "--symbol", "TEST:EXAMPLE", "--mode", "bars"]
    # Expectation corrected: "chart delivery refuses --input-tf 1" -> an in-session gap for bars, because closed
    # bars may be finer than the chart (include/pineforge/pineforge.h, strategy_stream_push_bar: an input bar has
    # a script-timeframe aggregate), and this warmup has one row in 15 minutes.
    for mode, input_tf, script_tf, refusal in (
            ("bars", "1", "15", "native warmup has an in-session gap"), ("bars", "7", "15", None),
            ("bars", "60", "15", None), ("bars", "2D", "W", None), ("bars", "W", "1M", None),
            ("ticks", "1", "15", None)):
        ledger = root / f"refused-{mode}-{input_tf}.sqlite"
        command = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--script-tf", script_tf,
                   "--symbol", "TEST:EXAMPLE", "--mode", mode, "--input-tf", input_tf, "--ledger", ledger]
        result = subprocess.run(list(map(str, command)), text=True, capture_output=True)
        require_refusal(result, "pineforge-live: " + (
            refusal or f"chart delivery refuses --input-tf {input_tf} with --script-tf {script_tf};"))
        assert not ledger.exists() and not Path(str(ledger) + ".lock").exists()
    # A zone whose clock changes, by each of its names. expectation corrected: ticks refused -> started,
    # because "The market's calendar says where each bar of the chart begins and ends" in both modes
    # (runner/README.md, "Warmup and feeds").
    for timeframe in ("D", "W"):
        write_csv(warmup, chart_rows(timeframe, timezone="America/New_York")[:24])
        for timezone in ("America/New_York", "US/Eastern", "EST5EDT", "EST5EDT,M3.2.0,M11.1.0"):
            for mode in ("bars", "ticks"):
                ledger = root / f"dst-{timeframe}-{timezone.replace('/', '-')}-{mode}.sqlite"
                checked([runner, "run", "--strategy", library, "--warmup", warmup,
                         "--feed", feed, "--ledger", ledger, "--mode", mode,
                         "--script-tf", timeframe, "--symbol", "TEST:EXAMPLE", "--timezone", timezone])
                assert ledger.exists()
    for name, rows in (("1m", chart_rows("1")[:24]), ("gap", chart_rows("15")[:24:2]),
                       ("unaligned", [{**bar, "ts_open": bar["ts_open"] + 60000} for bar in chart_rows("15")[:24]])):
        write_csv(warmup, rows)
        ledger = root / f"bad-warmup-{name}.sqlite"
        result = subprocess.run(list(map(str, base + ["--ledger", ledger])), text=True, capture_output=True)
        prefix = ("native warmup has an in-session gap" if name == "gap" else
                  "native warmup bar is not aligned to the configured calendar;")
        require_refusal(result, "pineforge-live: " + prefix)
        assert not ledger.exists()
    write_csv(warmup, chart_rows("15")[:24])
    for offset in (60000, 1800000):
        feed.write_text(json.dumps(dict(type="bar", bar={**chart_rows("15")[24],
                                                         "ts_open": chart_rows("15")[23]["ts_open"] + offset})) + "\n")
        ledger = root / f"bad-feed-{offset}.sqlite"
        result = subprocess.run(list(map(str, base + ["--ledger", ledger])), text=True, capture_output=True)
        require_refusal(result, "pineforge-live: input bar cadence must follow the configured input timeframe and session calendar")
        with sqlite3.connect(ledger) as database:
            assert database.execute("SELECT COUNT(*) FROM inputs").fetchone()[0] == 0
    # A finer bar whose high lies below its other prices is refused. Its chart bar would hide the fault.
    # expectation corrected: "native confirmed bar has ..." -> with "native stream refused: " in front, because the
    # strategy itself gets the finer bars now (runner/README.md, "Finer bars") and refuses one as any other bar.
    minutes = chart_rows("1")[:25]
    write_csv(warmup, minutes[:24])
    write_events(feed, [dict(type="bar", bar={**minutes[24], "h": minutes[24]["l"]})])
    ledger = root / "bad-shape.sqlite"
    result = subprocess.run(list(map(str, base + ["--input-tf", "1", "--ledger", ledger])),
                            text=True, capture_output=True)
    require_refusal(result, "pineforge-live: native stream refused: native confirmed bar has invalid OHLCV")
    with sqlite3.connect(ledger) as database:
        assert database.execute("SELECT COUNT(*) FROM inputs").fetchone()[0] == 0
    # A ledger that an old runner made of one-minute input under this chart belongs to another deployment
    # (runner/README.md, "Upgrading from 1-minute input"): it is refused and keeps its identity.
    feed.write_text("")
    for mode, input_tf in (("bars", "15"), ("ticks", "15"), ("bars", "1")):
        write_csv(warmup, chart_rows(input_tf)[:24])
        ledger = root / f"legacy-{mode}-{input_tf}.sqlite"
        command = base[:-1] + [mode, "--input-tf", input_tf, "--ledger", ledger]
        checked(command)
        document = dict(schema="pineforge-native-ledger/v1",
                        library=hashlib.sha256(Path(library).read_bytes()).hexdigest(),
                        warmup=hashlib.sha256(warmup.read_bytes()).hexdigest(),
                        mode=mode, input_tf="1", script_tf="15", session="24x7", timezone="UTC",
                        chart_timezone="UTC", symbol="TEST:EXAMPLE", name="strategy", webhook="",
                        parser=hashlib.sha256(b"").hexdigest(), parser_config=hashlib.sha256(b"{}").hexdigest(),
                        syminfo={}, inputs=[], overrides=[])
        digest = hashlib.sha256(json.dumps(document, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
        with sqlite3.connect(ledger) as database:
            database.execute("UPDATE metadata SET identity=?", (digest,))
        result = subprocess.run(list(map(str, command)), text=True, capture_output=True)
        require_refusal(result, "pineforge-live: native ledger deployment identity or schema mismatch (including webhook "
                                "routing, and one-minute input under a coarser chart); ")
        with sqlite3.connect(ledger) as database:
            assert database.execute("SELECT identity FROM metadata").fetchone() == (digest,)
    if os.name == "posix" and os.uname().sysname == "Linux":
        tzdir = root / "malformed-zoneinfo"
        (tzdir / "Bad").mkdir(parents=True)
        (tzdir / "Bad" / "Zone").write_bytes(b"TZif2" + bytes(39))
        ledger = root / "malformed-tzdata.sqlite"
        write_csv(warmup, chart_rows("D")[:24])
        config = config_for("D", timezone="Bad/Zone")
        config_path = root / "malformed-tzdata.json"
        config_path.write_text(json.dumps(config))
        # The run over history and the live run stop with one sentence: libc would read the name as UTC.
        # Without --calendar-check the oracle leaves the zone to the run.
        history, live = (subprocess.run(list(map(str, command)), text=True, capture_output=True,
                                        env={**os.environ, "TZDIR": str(tzdir)}) for command in (
            oracle_command(oracle, library, warmup, config_path, root / "malformed-tzdata.jsonl", "D")[:-1],
            [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--mode", "bars",
             "--ledger", ledger] + config_args(config)))
        for stopped in (history, live):
            assert stopped.returncode == 1, stopped.stderr
            assert f'the file of time zone "Bad/Zone" is cut short: {tzdir.resolve()}/Bad/Zone' in stopped.stderr
        assert not ledger.exists()


def hour_refusals(root, runner, library):
    """Bars of an hour from 9:30 on have no place for a print at a close at 16:00: "A closing print has to fit the feed's
    own bars" (docs/pages/streaming.md). The refusal says what to do. It names no setting that stops the run again."""
    opens = [int(datetime(2035, 2, day, hour, 30, tzinfo=ZoneInfo("UTC")).timestamp() * 1000)
             for day in (5, 6, 7) for hour in range(9, 16)]
    bars = [dict(ts_open=stamp, o=100, h=102, l=99, c=101, v=4) for stamp in (*opens, opens[-1] + 1800000)]
    warmup, feed = root / "hour.csv", root / "hour.jsonl"
    write_csv(warmup, bars[:-2])
    write_events(feed, [dict(type="bar", bar=bar) for bar in bars[-2:]])
    unfit = ". A closing print has to fit the feed's own bars: leave it out, "
    for name, told, text in (
            ("untold", [], "input bar cadence must follow the configured input timeframe and session calendar: the "
             f"market is closed at timestamp {bars[-1]['ts_open']}{unfit}or send shorter bars"),
            ("told", ["--syminfo", "closing_prints=last"], "native stream refused: native confirmed bar timestamp is "
             "out of order or off the input grid: it opens at 2035-02-07 16:00 (UTC), and by the run's hours the bars "
             f"around it open at 2035-02-07 15:30 (UTC) and at 2035-02-08 09:30 (UTC){unfit}and the setting "
             "closing_prints as well, or send shorter bars")):
        ledger = root / f"hour-{name}.sqlite"
        command = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--ledger", ledger,
                   "--mode", "bars", *config_args({**config_for("60"), "session": "0930-1600"}), *told]
        result = subprocess.run(list(map(str, command)), text=True, capture_output=True)
        require_refusal(result, "pineforge-live: " + text)
        with sqlite3.connect(ledger) as database:
            assert database.execute("SELECT COUNT(*) FROM inputs").fetchone()[0] == 1, name


def longer_day(root, runner, library):
    """A day can trade longer than its hours say. A bar at the usual close is refused then, and the refusal begins with
    that date's own hours ("If the market trades longer on a single day", docs/pages/streaming.md). Written as it says,
    with the real close, they let the run go on, on a chart of one hour and on one of four."""
    def at(day, minutes):
        return int(datetime(2035, 2, day, tzinfo=ZoneInfo("UTC")).timestamp() * 1000) + minutes * 60000

    bars = {day: [dict(ts_open=at(day, minutes), o=100, h=102, l=99, c=101, v=4)
                  for minutes in range(570, 1140 if day == 14 else 960, 30)] for day in (12, 13, 14, 15)}
    warmup, feed = root / "longer.csv", root / "longer.jsonl"
    write_csv(warmup, bars[12] + bars[13])
    write_events(feed, [dict(type="bar", bar=bar) for bar in bars[14] + bars[15]])
    advice = "--syminfo session_corrections=20350214=0930-<close>"
    for chart in ("60", "240"):
        def run(name, *told):
            ledger = root / f"longer-{chart}-{name}.sqlite"
            command = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--ledger", ledger,
                       "--mode", "bars", "--input-tf", "30",
                       *config_args({**config_for(chart), "session": "0930-1600"}), *told]
            result = subprocess.run(list(map(str, command)), text=True, capture_output=True)
            with sqlite3.connect(ledger) as database:
                return result, database.execute("SELECT COUNT(*) FROM inputs").fetchone()[0]

        result, taken = run("untold")
        require_refusal(result, "pineforge-live: input bar cadence must follow the configured input timeframe and session "
                                f"calendar: the market is closed at timestamp {at(14, 960)}. If the market trades longer "
                                f"on 2035-02-14, give the run that day's hours: {advice}. If the feed sends the closing "
                                "auction's price as a row of its own, set --syminfo closing_prints=last ")
        assert taken == 13, (chart, taken)
        result, taken = run("told", *advice.replace("<close>", "1900").split())
        assert result.returncode == 0, (chart, result.stderr)
        assert taken == len(bars[14]) + len(bars[15]), (chart, taken)


def minute_refusals(root, runner, library):
    """A chart of one minute keeps the rule of every other chart (runner/README.md, "Pine strategies use
    chart-timeframe input"), and the refusal names the first minute of the closed market."""
    minutes = chart_rows("1", True)[:20]  # Friday from 09:30 to 09:49, all its trading minutes.
    closing = minutes[-1]["ts_open"] + 60000
    closed = {**minutes[-1], "ts_open": closing}
    around = chart_rows("1")[:24]
    early = {**around[22], "ts_open": around[22]["ts_open"] - 30000}
    cadence = "input bar cadence must follow the configured input timeframe and session calendar: "
    # expectation corrected: the text as before -> with this behind it, because that minute begins at the
    # close itself, where a closing print stands, and such a refusal names the setting (the same place).
    # The setting has a word for each kind of such a feed (runner/README.md, the same place).
    # expectation corrected: with how to run a chart with early and late bars behind it, because the bar at the
    # close can be the first late one just as well (the same place).
    # expectation corrected: closing_prints=1 -> last, because that word is an answer on hours with a break, too
    # (the same place).
    # expectation corrected: "If the feed sends closing prints" -> "... the closing auction's price as a row of its own",
    # behind the hours of that date, because its trading can have gone on, and then the setting makes orders late ("If
    # the market trades longer on a single day", docs/pages/streaming.md).
    setting = (". If the market trades longer on 2025-03-07, give the run that day's hours: --syminfo "
               "session_corrections=20250307=0930-<close>. If the feed sends the closing auction's price as a row of "
               "its own, set --syminfo closing_prints=last for one at the last close of "
               "each trading day, closing_prints=all if it sends one in front of each break inside that day as well, "
               "such as noon or the end of a night. If the chart has early and late bars, give the run its whole day: "
               "all of its hours in --session, the regular ones in --syminfo regular_hours, and --syminfo "
               "session_kind=extended. For a share in New York --market-profile us-shares-extended has them")
    warmup, feed = root / "minute.csv", root / "minute.jsonl"

    def run(name, session, warm, live, *options, hours=None):
        ledger = root / f"minute-{name}.sqlite"
        write_csv(warmup, warm)
        write_events(feed, [dict(type="bar", bar=bar) for bar in live])
        config = config_for("1", session)
        config["session"] = hours or config["session"]
        command = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed,
                   "--ledger", ledger, "--mode", "bars", *config_args(config), *options]
        return ledger, subprocess.run(list(map(str, command)), text=True, capture_output=True)

    for name, session, warm, live, text in (
            ("closed-warmup", True, [*minutes, closed], [],
             "native warmup bar is not aligned to the configured calendar; warmup must contain chart bars at the "
             "input timeframe, labelled at session-aware opening times. The market is closed at timestamp "
             f"{closing}. A ledger begun with such a bar cannot go on: begin a new one{setting}"),
            ("gap-warmup", False, around[::2], [], "native warmup has an in-session gap"),
            ("closed-feed", True, minutes, [closed], f"{cadence}the market is closed at timestamp {closing}{setting}"),
            # expectation corrected: "add a day off to the run's session_holidays" -> the date in session_corrections,
            # because its entries join a market profile's, and a list of one's own replaces the whole of its days off.
            ("gap-feed", False, around[:22], [around[23]],
             f"{cadence}the first missing bar opens at 2025-01-01 00:22 (UTC). If the market was closed, call "
             "stream_advance_time with the opening time of your next bar, or name the date in the run's "
             "session_corrections, beside all other days off and short days, also those of the same year ahead of your "
             "first bar, such as 1 January: a day off as 20250101=DAYOFF, a short day with its hours."),
            # expectation corrected: "timestamp ... does not follow ..." with two numbers -> the time of the bar and those
            # of the bars around it, because the library's own refusal of a live bar names these.
            ("early-feed", False, around[:22], [early],
             f"{cadence}it opens at 2025-01-01 00:21:30 (UTC), and by the run's hours the bars around it open at "
             "2025-01-01 00:21 (UTC) and at 2025-01-01 00:22 (UTC)")):
        ledger, result = run(name, session, warm, live)
        require_refusal(result, "pineforge-live: " + text)
        if live:
            with sqlite3.connect(ledger) as database:
                assert database.execute("SELECT COUNT(*) FROM inputs").fetchone()[0] == 0, name
        else:
            assert not ledger.exists(), name

    # 1.16.0 took minutes of the closed market. Monday's first bar becomes the one it could have recorded.
    monday = chart_rows("1", True)[20]
    ledger, result = run("recorded", True, minutes[:19], [minutes[19], monday])
    assert result.returncode == 0, result.stderr
    with sqlite3.connect(ledger) as database:
        (text,) = database.execute("SELECT canonical_json FROM inputs WHERE input_index=1").fetchone()
        recorded = text.replace(str(monday["ts_open"]), str(closing))
        assert recorded != text, text
        database.execute("UPDATE inputs SET canonical_json=? WHERE input_index=1", (recorded,))
    ledger, result = run("recorded", True, minutes[:19], [minutes[19], closed])
    # The digest of the stored report still covers Monday's bar, so this ledger first notes that it gets no
    # checkpoint. A ledger of 1.16.0 has the digest of the bar that it took, and no such note.
    result.stderr = "\n".join(line for line in result.stderr.splitlines()
                              if not line.startswith('pineforge-live: {"checkpoint_diagnostic":'))
    require_refusal(result, f"pineforge-live: {cadence}the market is closed at timestamp {closing}{setting} "
                            "(the ledger holds this bar and cannot go on: begin a new one)")

    # With the setting the runner takes that minute, live and in the history, and goes on with Monday's.
    for name, warm, live in (("print-in-feed", minutes, [closed, monday]),
                             ("print-in-warmup", [*minutes, closed], [monday])):
        ledger, result = run(name, True, warm, live, "--syminfo", "closing_prints=1")
        assert result.returncode == 0, (name, result.stderr)
        with sqlite3.connect(ledger) as database:
            assert database.execute("SELECT COUNT(*) FROM inputs").fetchone()[0] == len(live), name
    # The feed's own print can come behind one that was handed in.
    ledger, result = run("second-print", True, minutes, [closed, {**closed, "v": 0}], "--syminfo", "closing_prints=1")
    require_refusal(result, f"pineforge-live: {cadence}a bar with this time has come already, 2025-03-07 09:50 "
                            "(America/New_York). Send one bar at a close, your own or the feed's")
    # Hours can go on for a while behind their close, as for an auction. What trades there belongs to the bar before.
    # expectation corrected: two refusals -> both rows are taken, because the history's is joined to that bar, as in a
    # run over history, and the feed's first one is named, for its bar has been calculated by then ("Hours can go on for
    # a while" in docs/pages/streaming.md).
    behind = {**closed, "ts_open": closing + 2 * 60000}
    for name, warm, live, named in (("ending-feed", minutes, [behind, monday], True),
                                    ("ending-warmup", [*minutes, behind], [monday], False)):
        ledger, result = run(name, True, warm, live, hours="0930-0950E0930-0955:23456")
        assert result.returncode == 0, (name, result.stderr)
        text = f"(first_close: {behind['c']}, first_day: 2025-03-07, first_time: 09:52)"
        assert (text in result.stderr) == named, result.stderr
        with sqlite3.connect(ledger) as database:
            assert database.execute("SELECT COUNT(*) FROM inputs").fetchone()[0] == len(live), name
    print("one-minute chart: closed minutes and gaps refused in warmup, feed and ledger PASS", flush=True)


def rows_behind_a_close(root, runner, oracle, library):
    """Hours can go on for a while behind their close. A bar that opens there is in the last one in front of that close,
    and a live run whose history has such bars waits with that last one until those hours are over ("Hours can go on for
    a while" in docs/pages/streaming.md). Here they go on for a minute, and the feed tells the time of every minute. A
    run that is broken off while the bar waits, and goes on from its ledger, has the orders and the report of one that
    isn't, with bars and with single trades. With bars the report is that of a run over history."""
    rows = []
    for index, bar in enumerate(chart_rows("1", True)[:80]):
        rows.append(bar)
        if index % 20 == 19:  # the last minute of a day, and the one behind the close
            rows.append(dict(ts_open=bar["ts_open"] + 60000, o=bar["c"], h=bar["c"] + 8, l=bar["c"] - 1,
                             c=bar["c"] + 6, v=9))
    history, live = rows[:42], rows[42:]  # Friday and Monday, and the two days behind them
    closing = live[20]["ts_open"]
    full, warmup, feed = (root / f"ending{name}" for name in (".csv", "-warmup.csv", ".jsonl"))
    write_csv(full, rows)
    write_csv(warmup, history)
    for chart, mode in (("1", "bars"), ("5", "bars"), ("1", "ticks")):
        config = dict(config_for(chart, True), session="0930-0950E0930-0951:23456")
        config_path = root / f"ending-{chart}.json"
        config_path.write_text(json.dumps(config))
        events = tick_events(live, "1", False) if mode == "ticks" else [
            event for bar in live
            for event in (dict(type="bar", bar=bar), dict(type="time", ts=bar["ts_open"] + 60000))]
        write_events(feed, events)
        ended = root / "ending-actions.jsonl"
        wanted = checked(oracle_command(oracle, library, warmup, config_path, ended, "1") + ["--stream-feed", feed]
                         if mode == "ticks" else oracle_command(oracle, library, full, config_path, ended, chart, "1"))
        assert wanted["trades_len"] > 0, (chart, mode, "vacuous reference")

        def run(name, *options):
            ledger = root / f"ending-{chart}-{mode}-{name}.sqlite"
            checked([runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--ledger", ledger,
                     "--mode", mode, "--input-tf", "1", *config_args(config), *options])
            with sqlite3.connect(ledger) as database:
                orders = [json.loads(row[0]) for row in database.execute("SELECT payload FROM events ORDER BY ordinal")]
            return [action_key(order) for order in orders], checked([runner, "report", "--ledger", ledger])["report"]

        orders, report = run("whole")
        assert orders, (chart, mode, "vacuous live actions")
        equal(wanted, report, f"a minute behind the close, chart {chart}, {mode}")
        waits = events.index(dict(type="time", ts=closing)) + 1
        run("broken", "--max-events", waits)
        equal([orders, report], list(run("broken")), f"broken off at the close, chart {chart}, {mode}")
    print("a minute behind the close: live as over history, and broken off in it PASS", flush=True)


def prove_prices_and_volumes(root, runner, oracle, library):
    """The warmup and the feed take what the run over all bars takes: prices at zero and below, and
    bars and trades without volume (an empty cell; null, or no field at all)."""
    rows = chart_rows("15")
    for bar in rows:
        for name in ("o", "h", "l", "c"):
            bar[name] = round(bar[name] - 100, 2)  # the wave swings around 100
    for index in (3, 81):
        rows[index].update(o=0, h=0, l=0, c=0)
    for index in (5, 70, 71):
        rows[index]["v"] = None
    split = 64  # two thirds
    config = config_for("15")
    config_path, full, warmup, feed = (root / name for name in (
        "any-price.json", "any-price-full.csv", "any-price-warmup.csv", "any-price-feed.jsonl"))
    config_path.write_text(json.dumps(config))
    write_csv(full, rows)
    write_csv(warmup, rows[:split])
    batch = checked(oracle_command(oracle, library, full, config_path, root / "any-price-actions.jsonl", "15"))
    assert batch["input_bars_processed"] == len(rows), batch["input_bars_processed"]
    assert min(trade["entry_price"] for trade in batch["trades"]) < 0, "no trade below zero to compare"
    bars = [dict(bar) for bar in rows[split:]]
    del bars[71 - split]["v"]
    trades = tick_events(rows[split:], "15", False)
    for event in trades:
        index = split + (event["seq"] - 1) // 4 if event["type"] == "tick" else None  # four trades a bar
        if index == 70:
            event["qty"] = None
        elif index == 71:
            del event["qty"]
        elif index == 72:
            event["qty"] = 0
    parts, (finer, count) = finer_rows(rows, "15"), FINER["15"]
    for mode, input_tf, history, events in (
            ("bars", "15", rows[:split], [dict(type="bar", bar=bar) for bar in bars]),
            ("bars", finer, parts[:split * count], [dict(type="bar", bar=bar) for bar in parts[split * count:]]),
            ("ticks", "15", rows[:split], trades)):
        write_csv(warmup, history)
        write_events(feed, events)
        ledger = root / f"any-price-{mode}-{input_tf}.sqlite"
        checked([runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed,
                 "--ledger", ledger, "--mode", mode, "--input-tf", input_tf] + config_args(config))
        report = checked([runner, "report", "--ledger", ledger])["report"]
        # expectation corrected: as many input bars as chart bars -> three times as many from the finer ones, because
        # the strategy gets these themselves (runner/README.md, "Finer bars").
        assert report["input_bars_processed"] == len(rows if input_tf == "15" else parts), (
            mode, input_tf, report["input_bars_processed"])
        if input_tf == finer:
            equal(of_chart_bars(batch), of_chart_bars(report), "any price batch/live, from finer bars")
        elif mode == "bars":
            equal(batch, report, "any price batch/live")
    print("prices at zero and below and bars without volume: live as over history PASS", flush=True)


def quiet_time(root, runner, library):
    """A time event says that nothing traded up to it (runner/README.md, "Confirmed OHLCV mode"): the next bar has
    no gap before it, also when the run starts again on its ledger. A bar before that time is refused."""
    rows = chart_rows("1")[:30]
    said = dict(type="time", ts=rows[24]["ts_open"])  # Nothing traded in the two minutes behind the warmup.
    live = [dict(type="bar", bar=bar) for bar in rows[24:]]
    warmup, feed, ledger = root / "quiet.csv", root / "quiet.jsonl", root / "quiet.sqlite"
    write_csv(warmup, rows[:22])
    write_events(feed, [said, *live])
    base = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--mode", "bars",
            *config_args(config_for("1")), "--ledger"]
    checked(base + [ledger, "--max-events", "2"])
    checked(base + [ledger])
    with sqlite3.connect(ledger) as database:
        assert database.execute("SELECT COUNT(*) FROM inputs").fetchone()[0] == 1 + len(live)
    write_events(feed, [said, dict(type="bar", bar=rows[23])])
    result = subprocess.run(list(map(str, base + [root / "before-the-time.sqlite"])), text=True, capture_output=True)
    # expectation corrected: "timestamp ... does not follow ..." with two numbers -> the time of the bar and the one that
    # the run was told, because this one is the reason.
    require_refusal(result, "pineforge-live: input bar cadence must follow the configured input timeframe and session "
                            "calendar: it opens at 2025-01-01 00:23 (UTC), ahead of the time that the run was told already, "
                            "2025-01-01 00:24 (UTC)")
    # On finer bars the time can be said inside a chart bar. The strategy then has the same chart bars as from a
    # feed of them: the one before that time without its last part, the one behind it without its first. The one
    # before it ends with the time event itself: the chart bars and the trades are the same there, too.
    rows, split, (finer, count) = chart_rows("15")[:32], 24, FINER["15"]
    parts = finer_rows(rows, "15")
    before, behind = parts[25 * count:26 * count - 1], parts[28 * count + 1:29 * count]

    def joined(index, some):
        return dict(ts_open=rows[index]["ts_open"], o=some[0]["o"], h=max(bar["h"] for bar in some),
                    l=min(bar["l"] for bar in some), c=some[-1]["c"], v=sum(bar["v"] for bar in some))

    reports = []
    for input_tf, history, first, until, last in (
            ("15", rows[:split], [rows[24], joined(25, before)], rows[28]["ts_open"],
             [joined(28, behind), *rows[29:]]),
            (finer, parts[:split * count], [*parts[24 * count:25 * count], *before], behind[0]["ts_open"],
             [*behind, *parts[29 * count:]])):
        write_csv(warmup, history)
        write_events(feed, [*(dict(type="bar", bar=bar) for bar in first), dict(type="time", ts=until),
                            *(dict(type="bar", bar=bar) for bar in last)])
        command = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--mode", "bars",
                   *config_args(config_for("15")), "--input-tf", input_tf, "--ledger", root / f"quiet-{input_tf}.sqlite"]
        for stop in (["--max-events", len(first) + 1], []):  # up to the time event, then to the end
            checked(command + stop)
            reports.append(checked([runner, "report", "--ledger", root / f"quiet-{input_tf}.sqlite"])["report"])
        # expectation corrected: the chart's bars -> each bar of the feed, because the strategy gets the finer bars
        # themselves (runner/README.md, "Finer bars").
        taken = len(history) + len(first) + len(last)
        assert reports[-1]["input_bars_processed"] == taken, (input_tf, taken, reports[-1]["input_bars_processed"])
        assert reports[-1]["script_bars_processed"] == len(rows) - 2, (input_tf, reports[-1]["script_bars_processed"])
    equal(list(map(of_chart_bars, reports[:2])), list(map(of_chart_bars, reports[2:])),
          "quiet time inside a chart bar")
    # The end of a finer bar is known: a time before it is refused.
    write_csv(warmup, parts[:split * count])
    write_events(feed, [dict(type="bar", bar=parts[split * count]),
                        dict(type="time", ts=parts[split * count]["ts_open"] + 60000)])
    result = subprocess.run(list(map(str, command[:-1] + [root / "time-goes-back.sqlite"])),
                            text=True, capture_output=True)
    require_refusal(result, "pineforge-live: native stream refused: native time advance regresses the decision floor")
    print("quiet time in bars mode: taken, replayed after a restart, an earlier bar refused PASS", flush=True)


def monday_opens_on_sunday(root, runner, oracle, library):
    """These hours name their days and have a night apart from the day. So they put a Monday's on Friday's evening, and
    this market trades it on Sunday's. The run goes on over the weekend in its warmup and live, also behind a Friday
    that it lists as a day off, on the chart's own bars and on finer ones, and its report is that of the run over
    history. The strategy gets each chart bar of that night with its last finer bar, and a missing bar is refused as
    on the evening behind it (docs/pages/streaming.md)."""
    zone, quarter = ZoneInfo("America/Chicago"), 15 * 60000
    monday, faults = datetime(2025, 1, 6, tzinfo=zone), []

    @contextmanager
    def gathered():
        """The faults are told at the end, so that none hides the ones behind it."""
        try:
            yield
        except AssertionError as fault:
            faults.append(str(fault)[:400])

    def stamp(days, hours):
        return int((monday + timedelta(days=days, hours=hours)).timestamp() * 1000)

    # Four weeks of quarters of an hour, a night from 19:00 to 7:45 and a day from 8:30 to 13:20 for each date.
    dates, quarters, off = [], [], 18  # the third Friday, 24 January
    for day in (week + weekday for week in (0, 7, 14, 21) for weekday in range(5)):
        if day == off:
            continue
        dates.append([])
        for first, count in ((stamp(day - 1, 19), 51), (stamp(day, 8.5), 20)):
            for index in range(count):
                opening, close = (round(100 + 15 * math.sin((len(quarters) + step) / 40), 2) for step in (0, 1))
                quarters.append(dict(ts_open=first + index * quarter, o=opening, h=max(opening, close) + 2,
                                     l=min(opening, close) - 2, c=close, v=4))
            dates[-1].append(quarters[-count:])

    def chart_bars(hours, timeframe):
        """A U counts the bars on from the night, a comma begins anew. A day has both."""
        bars, width = [], 86400000 if timeframe == "D" else int(timeframe) * 60000
        for night, by_day in dates:
            for part in ([night + by_day] if "U" in hours or timeframe == "D" else [night, by_day]):
                held = {}
                for bar in part:
                    held.setdefault((bar["ts_open"] - part[0]["ts_open"]) // width, []).append(bar)
                # expectation corrected: the hourly bar that trades from 8:30 on had that time -> 8:00, where the count
                # opens it, because the run over history has it there (bars_that_open_in_a_break).
                bars += [dict(ts_open=part[0]["ts_open"] + place * width, o=some[0]["o"],
                              h=max(bar["h"] for bar in some), l=min(bar["l"] for bar in some), c=some[-1]["c"],
                              v=sum(bar["v"] for bar in some))
                         for place, some in held.items()]
        return bars

    begin, sunday = stamp(8, 19), stamp(13, 19)  # The feed begins on a Tuesday evening.
    full, warmup, feed = (root / f"monday{name}" for name in (".csv", "-warmup.csv", ".jsonl"))
    for joined, hours in (("comma", "1900-0745,0830-1320:23456"), ("U", "1900-0745U0830-1320:23456")):
        def config(timeframe):
            usual = config_for(timeframe)
            return dict(usual, timezone="America/Chicago", session=hours,
                        syminfo=[*usual["syminfo"], ["session_holidays", "20250124"]])

        def run(name, timeframe, input_tf, bars, *options):
            write_csv(warmup, [bar for bar in bars if bar["ts_open"] < begin])
            write_events(feed, [dict(type="bar", bar=bar) for bar in bars if bar["ts_open"] >= begin])
            ledger = root / f"monday-{joined}-{name}-{timeframe}-{input_tf}.sqlite"
            command = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--ledger", ledger,
                       "--mode", "bars", "--input-tf", input_tf, *config_args(config(timeframe)), *options]
            return ledger, subprocess.run(list(map(str, command)), text=True, capture_output=True)

        def reported(ledger, result):
            assert result.returncode == 0, (ledger.name, result.stderr)
            return checked([runner, "report", "--ledger", ledger])["report"]

        # expectation corrected: from quarters the report of a run over the chart's bars -> the chart bars and the
        # trades of a run over the quarters, because the strategy joins them itself, and "its chart bars, trades and
        # requests are those of a backtest over the same finer bars" (runner/README.md, "Finer bars").
        for timeframe in ("15", "60", "240", "D"):
            config_path = root / f"monday-{joined}-{timeframe}.json"
            config_path.write_text(json.dumps(config(timeframe)))
            for input_tf in {"15", timeframe} - {"D"}:
                bars = quarters if input_tf == "15" else chart_bars(hours, timeframe)
                write_csv(full, bars)
                batch = checked(oracle_command(oracle, library, full, config_path, root / "monday-actions.jsonl",
                                               timeframe, input_tf)[:-1])
                assert timeframe == "D" or batch["trades_len"] > 0, (timeframe, "vacuous batch")
                compared = dict if input_tf == timeframe else of_chart_bars
                with gathered():
                    equal(compared(batch), compared(reported(*run("whole", timeframe, input_tf, bars))),
                          f"Monday's night on Sunday, {joined}, chart {timeframe}, bars of {input_tf}")

        # The first and the last hour of Sunday's night, each with its last quarter.
        for last in (sunday + 3 * quarter, sunday + 50 * quarter):
            events = sum(begin <= bar["ts_open"] <= last for bar in quarters)
            wanted = sum(bar["ts_open"] <= last for bar in chart_bars(hours, "60"))
            with gathered():
                report = reported(*run(f"hour-{last}", "60", "15", quarters, "--max-events", events))
                assert report["script_bars_processed"] == wanted, (
                    "a late chart bar", joined, last, wanted, report["script_bars_processed"])

        for timeframe in ("15", "60"):
            for evening in (sunday, stamp(14, 19)):
                lost = range(evening + 12 * quarter, evening + 51 * quarter)  # from 22:00 to 7:45
                _, result = run(f"gap-{evening}", timeframe, "15",
                                [bar for bar in quarters if bar["ts_open"] not in lost])
                missing = datetime.fromtimestamp(lost.start / 1000, zone).strftime("%Y-%m-%d %H:%M")
                with gathered():
                    require_refusal(
                        result, "pineforge-live: input bar cadence must follow the configured input timeframe "
                                f"and session calendar: the first missing bar opens at {missing} "
                                "(America/Chicago). If the market was closed, call stream_advance_time with ")
    assert not faults, "\n".join(faults)
    print("Monday's night on Sunday's evening: live as over history, a missing bar refused PASS", flush=True)


def bars_that_open_in_a_break(root, runner, oracle, library):
    """Where a U joins the parts of a day, the chart's bars count on over the break between them. So one can open inside
    the break and trade only behind it. It has the time at which the count opens it, not that of its first trade: "The
    bars within a day have one grid for the chart, a request, `time`" (docs/pages/mtf.md). So it is in a run over
    history and live, from the chart's own bars and from finer ones. The prices are made up."""
    monday, day, hour, quarter = 1736121600000, 86400000, 3600000, 900000  # 6 January 2025, 0:00 UTC
    full, warmup, feed, config_path = (root / f"break{name}" for name in (".csv", "-warmup.csv", ".jsonl", ".json"))
    faults = []
    # The hours, the hour from which they count, the parts of a date in hours from its midnight, and when the bar opens
    # that trades from the second part on.
    for hours, counts_from, parts, opens in (
            ("0900-1130U1230-1500:23456", 9, ((9, 11.5), (12.5, 15)), 12),
            ("1715-0300A1700U0915-1200U1300-1630:23456", -7, ((-6.75, 3), (9.25, 12), (13, 16.5)), 9),
            ("1500-0500U0845-1345:23456", -9, ((-9, 5), (8.75, 13.75)), 8)):
        rows, bars, begin = [], [], monday + 4 * day + int(parts[0][0] * hour)  # live from the first Friday on
        for date in (week + weekday for week in (0, 7) for weekday in range(5)):
            for first, end in parts:
                # The night of a Monday trades on Friday's evening.
                midnight = monday + (date - 2 if first < 0 and date % 7 == 0 else date) * day
                for stamp in range(midnight + int(first * hour), midnight + int(end * hour), quarter):
                    opening, close = (round(100 + 15 * math.sin((len(rows) + step) / 8), 2) for step in (0, 1))
                    row = dict(ts_open=stamp, o=opening, h=max(opening, close) + 2, l=min(opening, close) - 2,
                               c=close, v=4)
                    rows.append(row)
                    # No bar opens ahead of the day itself.
                    label = max(stamp - (stamp - monday - counts_from * hour) % hour,
                                midnight + int(parts[0][0] * hour))
                    if not bars or bars[-1]["ts_open"] != label:
                        bars.append(dict(row, ts_open=label))
                    else:
                        whole = bars[-1]
                        whole.update(h=max(whole["h"], row["h"]), l=min(whole["l"], row["l"]), c=close,
                                     v=whole["v"] + row["v"])
        wanted = [bar["ts_open"] for bar in bars]
        assert monday + opens * hour in wanted and monday + int(parts[1][0] * hour) not in wanted, hours
        config = dict(config_for("60"), session=hours)
        config_path.write_text(json.dumps(config))
        write_csv(full, rows)
        runs = {"over history": checked([oracle, library, full, "60", root / "break-actions.jsonl", "--input-tf", "15",
                                         "--distribution", "3", "--config", config_path])}
        for name, input_tf, given in (("live from the chart's own bars", "60", bars),
                                      ("live from finer bars", "15", rows)):
            write_csv(warmup, [bar for bar in given if bar["ts_open"] < begin])
            write_events(feed, [dict(type="bar", bar=bar) for bar in given if bar["ts_open"] >= begin])
            ledger = root / f"break-{opens}-{input_tf}.sqlite"
            checked([runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--ledger", ledger,
                     "--mode", "bars", "--input-tf", input_tf, *config_args(config)])
            runs[name] = checked([runner, "report", "--ledger", ledger])["report"]
        for name, report in runs.items():
            got = [point["time_ms"] for point in report["equity_curve"]]
            if got == wanted:
                continue
            shown = [" and ".join(time.strftime("%Y-%m-%d %H:%M", time.gmtime(stamp / 1000)) for stamp in pair)
                     for pair in zip(got, wanted) if pair[0] != pair[1]][:1]
            faults.append(f"{hours}, {name}: {len(got)} chart bars of {len(wanted)}, first unlike, got and expected: "
                          f"{shown[0] if shown else 'none'}")
    assert not faults, "\n".join(faults)
    print("a chart bar that opens in a break has the time of its opening: live as over history PASS", flush=True)


def chart_bars_that_hours_cut(root, runner, library):
    """closing_prints=last says that the feed sends one more bar at the last close of each trading day alone
    (docs/pages/streaming.md). The chart bar that this close cuts short waits for it. The one that noon cuts short comes
    with its own last finer bar. A print at noon all the same comes behind it: it is in no chart bar, and the run names
    it. closing_prints=all, or 2, says that the feed sends one at noon as well: that chart bar waits, too. A chart bar
    in which the hours open again behind a print goes on: a day behind noon, a week or a month behind a day.
    On these hours a start with 1 or true is asked which of the two it is, so the runs here say last."""
    monday, known = 1736121600000, 16  # 6 January 2025, and the chart bars of the two days in the warmup

    def rows(day, first, last):
        result = []
        for minutes in range(first, last + 1, 15):
            index = day * 96 + minutes // 15
            opening, close = (round(100 + 15 * math.sin((index + step) / 4), 2) for step in (0, 1))
            result.append(dict(ts_open=monday + day * 86400000 + minutes * 60000, o=opening, h=max(opening, close) + 2,
                               l=min(opening, close) - 2, c=close, v=4))
        return result

    config = dict(config_for("45"), session="0930-1200,1300-1545:23456")
    warmup, feed = root / "cut.csv", root / "cut.jsonl"

    def run(word, name, live, config=config):
        write_events(feed, [dict(type="bar", bar=bar) for bar in live])
        ledger = root / f"cut-{word}-{name}.sqlite"
        command = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--ledger", ledger,
                   "--mode", "bars", "--input-tf", "15", *config_args(config), "--syminfo", f"closing_prints={word}"]
        return ledger, subprocess.run(list(map(str, command)), text=True, capture_output=True)

    write_csv(warmup, [bar for day in (0, 1) for bar in (*rows(day, 570, 705), *rows(day, 780, 945))])
    morning, print_at_noon = rows(2, 570, 705), rows(2, 720, 720)
    for word, name, live, wanted, named in (
            ("last", "noon", morning, 4, False),
            ("last", "print-at-noon", [*morning, *print_at_noon, *rows(2, 780, 810)], 5, True),
            ("last", "close", [*morning, *rows(2, 780, 930)], 7, False),
            ("last", "print-at-the-close", [*morning, *rows(2, 780, 945)], 8, False),
            ("all", "noon", morning, 3, False), ("all", "print-at-noon", [*morning, *print_at_noon], 4, False),
            ("2", "print-at-noon", [*morning, *print_at_noon], 4, False)):
        ledger, result = run(word, name, live)
        assert result.returncode == 0, (word, name, result.stderr)
        got = checked([runner, "report", "--ledger", ledger])["report"]["script_bars_processed"]
        assert got == known + wanted, (word, name, known + wanted, got)
        assert ("in front of a break inside the trading day" in result.stderr) == named, (word, name, result.stderr)
    # A history with a print at noon shows that the feed sends them there. The refusal names the word for it.
    write_csv(warmup, [bar for day in (0, 1) for bar in (*rows(day, 570, 705), *rows(day, 720, 720),
                                                         *rows(day, 780, 945))])
    _, result = run("last", "print-in-the-history", morning)
    require_refusal(result, "pineforge-live: the history's bar of 2025-01-06 12:00 (UTC) is a closing print in front of "
                            "a break inside the trading day, but closing_prints says that prints come at the last close "
                            "of each trading day alone. If the feed sends one there, too, set --syminfo "
                            "closing_prints=all, else leave such bars out of the history")
    _, result = run("all", "print-in-the-history", morning)
    assert result.returncode == 0, result.stderr

    def chart_bars(name, wanted, *what):
        ledger, result = run(*what)
        assert result.returncode == 0, (name, result.stderr)
        got = checked([runner, "report", "--ledger", ledger])["report"]["script_bars_processed"]
        assert got == wanted, (name, wanted, got)

    # A listed day can close at noon. The print there is that of its last close, also in the history.
    write_csv(warmup, [*rows(0, 570, 720), *rows(1, 570, 705), *rows(1, 780, 945)])
    short = dict(config, syminfo=[*config["syminfo"], ["session_corrections", "20250106=0930-1200"]])
    chart_bars("a short day", 4 + 8 + 4, "last", "short-day", morning, short)

    # Five weeks, from Monday, 27 January, to Friday, 28 February. The last bar of each chart comes with the last print.
    weekdays = [day for day in range(21, 54) if day % 7 < 5]
    for chart, word, wanted in (("D", "all", 25), ("W", "last", 5), ("W", "all", 5), ("M", "last", 2), ("M", "all", 2)):
        days = [[*rows(day, 570, 720 if word == "all" else 705), *rows(day, 780, 945)] for day in weekdays]
        write_csv(warmup, [bar for day in days[:8] for bar in day])
        chart_bars(f"chart {chart}, {word}", wanted, word, f"chart-{chart}", [bar for day in days[8:] for bar in day],
                   dict(config, script_tf=chart))
    print("chart bars that noon and the day's close cut short: closing_prints=last waits at the close alone, all at "
          "both, a history with a print at noon needs all, and a day, a week or a month goes on behind a print PASS",
          flush=True)


def print_that_does_not_come(root, runner, library):
    """The feed has promised closing prints. The run names the first close without one (closing_print_missing in
    docs/pages/report-schema.md) with the next finer bar. While a live feed is silent the runner says by the computer's
    clock that the print hasn't come yet. One that comes then still counts."""
    def row(stamp):
        return dict(ts_open=stamp, o=100, h=101, l=99, c=100, v=1)

    def command(config, name, feed, *options):
        write_csv(root / f"{name}.csv", config.pop("warmup"))
        result = [runner, "run", "--strategy", library, "--warmup", root / f"{name}.csv", "--feed", feed, "--ledger",
                  root / f"{name}.sqlite", "--mode", "bars", *config_args(config), "--syminfo", "closing_prints=1"]
        return list(map(str, [*result, *options]))

    # The chart bar of 15:30 holds the close, so that bar alone wouldn't tell whether the print came.
    monday = 1736121600000  # 6 January 2025
    days = [[row(monday + (day * 1440 + minutes) * 60000) for minutes in range(570, 946, 15)] for day in range(4)]
    for name, wednesday, named in (("missing-none", days[2], 0), ("missing-one", days[2][:-1], 1)):
        feed = root / f"{name}.jsonl"
        write_events(feed, [dict(type="bar", bar=bar) for bar in (*days[1], *wednesday, days[3][0])])
        config = dict(config_for("45"), session="0930-1545:23456", warmup=days[0])
        result = subprocess.run(command(config, name, feed, "--input-tf", "15"), text=True, capture_output=True)
        assert result.returncode == 0, (name, result.stderr)
        assert result.stderr.count("closing_print_missing") == named, (name, result.stderr)
        assert result.stderr.count("(first_day: 2025-01-08, first_time: 15:45)") == named, (name, result.stderr)

    # A market whose ten minutes of today ended four minutes ago. Its zone keeps them away from midnight.
    closed = int(time.time()) // 60 * 60 - 240
    west = not 1 <= time.gmtime(closed).tm_hour <= 22
    opens, closes = (time.strftime("%H%M", time.gmtime(closed - 43200 * west - early)) for early in (600, 0))
    yesterday, today = ([row((closed - 86400 * back - 600 + 60 * minute) * 1000) for minute in range(11)]
                        for back in (1, 0))
    zone = "Etc/GMT+12" if west else "UTC"
    config = dict(config_for("1"), session=f"{opens}-{closes}:1234567", warmup=yesterday, timezone=zone)
    with subprocess.Popen(command(config, "late", "-", "--feed-idle-timeout", "60"), text=True, stdin=subprocess.PIPE,
                          stdout=subprocess.DEVNULL, stderr=subprocess.PIPE) as process:
        lines = [json.dumps(dict(type="bar", bar=bar)) + "\n" for bar in today]
        process.stdin.writelines(lines[:-1])
        process.stdin.flush()
        said = ""
        for line in process.stderr:
            said += line
            if "hasn't come yet" in line:
                break
        assert f" {closes[:2]}:{closes[2:]} ({zone}) hasn't come yet" in said, said
        process.stdin.write(lines[-1])
        process.stdin.close()
        said += process.stderr.read()
        assert process.wait() == 0 and "closing_print_missing" not in said, said
    report = checked([runner, "report", "--ledger", root / "late.sqlite"])["report"]
    assert report["input_bars_processed"] == len(yesterday) + len(today), report["input_bars_processed"]
    print("a closing print that doesn't come is named with the next bar, a late one soon behind the close PASS",
          flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("runner")
    parser.add_argument("oracle")
    parser.add_argument("library")
    parser.add_argument("--engine-only", action="store_true")
    parser.add_argument("--timeframe", choices=("1", "5", "7", "15", "60", "120", "D", "W"))
    parser.add_argument("--split", type=int, default=24)
    parser.add_argument("--output-dir", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="chart-input-") as temporary:
        root = args.output_dir or Path(temporary)
        root.mkdir(parents=True, exist_ok=True)
        clocks = ((args.timeframe, False),) if args.timeframe else (
            ("1", False), ("5", False), ("15", False), ("60", False), ("120", False),
            ("1", True), ("15", True), ("D", False), ("W", False))
        for timeframe, session in clocks:
            target = root / f"{timeframe}-{session}"
            target.mkdir(exist_ok=True)
            prove(target, args.runner, args.oracle, args.library, timeframe, session, args.engine_only, args.split)
        if not args.engine_only:
            refusals(root, args.runner, args.oracle, args.library)
            minute_refusals(root, args.runner, args.library)
            hour_refusals(root, args.runner, args.library)
            longer_day(root, args.runner, args.library)
            rows_behind_a_close(root, args.runner, args.oracle, args.library)
            prove_prices_and_volumes(root, args.runner, args.oracle, args.library)
            quiet_time(root, args.runner, args.library)
            bars_that_open_in_a_break(root, args.runner, args.oracle, args.library)
            monday_opens_on_sunday(root, args.runner, args.oracle, args.library)
            chart_bars_that_hours_cut(root, args.runner, args.library)
            print_that_does_not_come(root, args.runner, args.library)
    print("chart-input contract PASS", flush=True)


if __name__ == "__main__":
    main()
