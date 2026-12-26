"""A live run on the bars of the market's calendar gives what a run over history gives."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timedelta
import json
import math
from pathlib import Path
import sqlite3
import subprocess
import tempfile
from zoneinfo import ZoneInfo

from native_live_chart_input_e2e import (
    actions, chart_rows, checked, config_args, config_for, of_chart_bars, oracle_command, require_refusal, write_events,
)
from native_live_report_e2e import action_key, equal, write_csv


def session_windows(session):
    """Opening/closing wall-clock times of each window in a "HHMM-HHMM,...:days" session."""
    windows = []
    for window in session.split(":")[0].split(","):
        opening, closing = window.split("-")
        windows.append((int(opening[:2]), int(opening[2:]), int(closing[:2]), int(closing[2:])))
    return windows


def calendar_rows(timeframe, timezone, session, first_day):
    zone = ZoneInfo(timezone)
    day = datetime.fromisoformat(first_day).replace(tzinfo=zone)
    intervals = []
    for day_offset in range(6):
        trading_day = day + timedelta(days=day_offset)
        if session != "24x7" and trading_day.weekday() >= 5:
            continue
        if session == "0930-1600:23456":
            opening = trading_day.replace(hour=9, minute=30)
            closing = trading_day.replace(hour=16)
        elif "," in session:
            period = int(timeframe) * 60000
            for hour, minute, end_hour, end_minute in session_windows(session):
                start = int(trading_day.replace(hour=hour, minute=minute).timestamp() * 1000)
                end = int(trading_day.replace(hour=end_hour, minute=end_minute).timestamp() * 1000)
                intervals.extend((stamp, min(stamp + period, end))
                                 for stamp in range(start, end, period))
            continue
        elif session == "1700-1700:23456":
            opening = (trading_day - timedelta(days=1)).replace(hour=17)
            closing = trading_day.replace(hour=17)
        else:
            opening = trading_day
            closing = trading_day + timedelta(days=1)
        start = int(opening.timestamp() * 1000)
        end = int(closing.timestamp() * 1000)
        period = int(timeframe) * 60000
        intervals.extend((stamp, min(stamp + period, end))
                         for stamp in range(start, end, period))
    rows = []
    for index, (stamp, end) in enumerate(intervals):
        opening = round(100 + 15 * math.sin(index / 4), 2)
        close = round(100 + 15 * math.sin((index + 1) / 4), 2)
        rows.append(dict(ts_open=stamp, o=opening, h=max(opening, close) + 2,
                         l=min(opening, close) - 2, c=close, v=4))
    return rows, intervals


def prints(rows, intervals):
    events = []
    sequence = 1
    for bar, (stamp, end) in zip(rows, intervals):
        duration = end - stamp
        pending = [dict(type="tick", ts=stamp + offset, seq=sequence + index,
                        price=price, qty=1)
                   for index, (offset, price) in enumerate(zip(
                       (0, duration // 3, 2 * duration // 3, duration - 1),
                       (bar["o"], bar["h"], bar["l"], bar["c"])))]
        sequence += 4
        pending.extend(dict(type="time", ts=boundary)
                       for boundary in range(stamp + 60000, end + 1, 60000))
        events.extend(sorted(pending, key=lambda event: (event["ts"], event["type"] != "time")))
    return events


def cells():
    yield "7", "UTC", "24x7", "2025-01-01"
    yield "60", "UTC", "0930-1130,1300-1500:23456", "2025-01-06"
    yield "30", "UTC", "0930-1130,1300-1500:23456", "2025-01-06"
    yield "60", "UTC", "0900-1200,1300-1500:23456", "2025-01-06"
    yield "60", "Asia/Tokyo", "0900-1130,1230-1500:23456", "2025-01-06"
    for first_day in ("2025-03-06", "2025-10-30"):
        for timeframe in ("240", "45", "120"):
            yield timeframe, "America/New_York", "24x7", first_day
        for session in ("1700-1700:23456", "0930-1600:23456"):
            yield "240", "America/New_York", session, first_day
        yield "240", "UTC", "24x7", first_day
        for session in ("24x7", "1700-1700:23456", "0930-1600:23456"):
            yield "60", "America/New_York", session, first_day


def prove(root, runner, oracle, library, cell, probe):
    timeframe, timezone, session, first_day = cell
    name = "-".join((timeframe, timezone.replace("/", "_"), session.replace(":", "_"), first_day))
    target = root / name
    target.mkdir(parents=True, exist_ok=True)
    rows, intervals = calendar_rows(timeframe, timezone, session, first_day)
    config = config_for(timeframe, timezone=timezone)
    config["session"] = session
    config_path = target / "config.json"
    config_path.write_text(json.dumps(config))
    full, warmup = target / "full.csv", target / "warmup.csv"
    write_csv(full, rows)
    split = 2
    write_csv(warmup, rows[:split])
    batch_actions = target / "batch-actions.jsonl"
    batch = checked(oracle_command(oracle, library, full, config_path, batch_actions, timeframe))
    (target / "batch-report.json").write_text(json.dumps(batch))
    assert batch["trades_len"] > 0, (name, "vacuous batch")
    receipts = []
    for mode in ("bars", "ticks"):
        feed = target / f"{mode}.jsonl"
        events = ([dict(type="bar", bar=bar) for bar in rows[split:]] if mode == "bars"
                  else prints(rows[split:], intervals[split:]))
        write_events(feed, events)
        ledger = target / f"{mode}.sqlite"
        command = [runner, "run", "--strategy", library, "--warmup", warmup,
                   "--feed", feed, "--ledger", ledger, "--mode", mode] + config_args(config)
        result = subprocess.run(list(map(str, command)), text=True, capture_output=True)
        (target / f"{mode}.log").write_text(result.stdout + result.stderr)
        receipt = dict(timeframe=timeframe, timezone=timezone, session=session, first_day=first_day,
                       mode=mode, returncode=result.returncode, stderr=result.stderr.strip(),
                       ledger_created=ledger.exists())
        receipts.append(receipt)
        print(json.dumps(receipt), flush=True)
        if probe:
            continue
        assert result.returncode == 0, receipt
        direct_actions = target / f"direct-{mode}-actions.jsonl"
        direct = checked(oracle_command(oracle, library, warmup, config_path, direct_actions, timeframe)
                         + ["--stream-feed", feed])
        assert direct["trades_len"] > 0, (name, mode, "vacuous stream")
        actual = checked([runner, "report", "--ledger", ledger])["report"]
        equal(direct, actual, "calendar runner/direct")
        if mode == "bars":
            equal(batch, actual, "calendar chart batch/runner")
            equal([action_key(row) for row in actions(batch_actions)],
                  [action_key(row) for row in actions(direct_actions)], "calendar physical actions")
    return receipts


def confirmed_reporter_cells():
    # The issue's two controls and four failures, all at 09:30 local.
    yield "UTC daily control", "UTC", "1D", ("2026-03-05", "2026-03-06", "2026-03-09")
    yield "NY daily winter control", "America/New_York", "1D", (
        "2026-01-08", "2026-01-09", "2026-01-12")
    yield "NY daily spring", "America/New_York", "1D", (
        "2026-03-05", "2026-03-06", "2026-03-09")
    yield "NY daily autumn", "America/New_York", "1D", (
        "2026-10-29", "2026-10-30", "2026-11-02")
    yield "NY weekly spring", "America/New_York", "1W", (
        "2026-02-23", "2026-03-02", "2026-03-09")
    yield "NY weekly autumn", "America/New_York", "1W", (
        "2026-10-19", "2026-10-26", "2026-11-02")


def prove_confirmed_reporter(root, oracle, library):
    failures = []
    for name, timezone, timeframe, dates in confirmed_reporter_cells():
        target = root / ("confirmed-" + name.replace(" ", "-"))
        target.mkdir(parents=True, exist_ok=True)
        zone = ZoneInfo(timezone)
        rows = [
            dict(ts_open=int(datetime.fromisoformat(day + "T09:30:00").replace(
                tzinfo=zone).timestamp() * 1000),
                 o=100 + index, h=102 + index, l=99 + index, c=101 + index, v=1000)
            for index, day in enumerate(dates)
        ]
        config = dict(symbol="TEST:EXAMPLE", script_tf=timeframe, timezone=timezone,
                      chart_timezone=timezone, session="0930-1600:23456",
                      syminfo=[], inputs=[], overrides=[])
        config_path = target / "config.json"
        config_path.write_text(json.dumps(config))
        full, warmup, feed = target / "full.csv", target / "warmup.csv", target / "feed.jsonl"
        write_csv(full, rows)
        write_csv(warmup, rows[:2])
        write_events(feed, [dict(type="bar", bar=rows[2])])
        batch_path, stream_path = target / "batch-actions.jsonl", target / "stream-actions.jsonl"
        # The existing oracle loads the unchanged runner/examples/strategy.cpp
        # module and calls its C ABI. This is direct confirmed input, without a
        # live-runner startup request or any tick/clock event.
        common = ["--input-tf", timeframe, "--distribution", "3", "--config", config_path]
        try:
            batch = checked([oracle, library, full, timeframe, batch_path] + common)
            streamed = checked([oracle, library, warmup, timeframe, stream_path]
                               + common + ["--stream-feed", feed])
            assert batch["input_bars_processed"] == streamed["input_bars_processed"] == 3, name
            assert batch["script_bars_processed"] == streamed["script_bars_processed"] == 3, name
            equal(batch, streamed, name + " confirmed batch/stream report")
            expected_actions, actual_actions = actions(batch_path), actions(stream_path)
            equal([action_key(row) for row in expected_actions],
                  [action_key(row) for row in actual_actions], name + " confirmed physical actions")
            assert len(actual_actions) == 1, (name, "pending warmup entry must fill")
            fill = actual_actions[0]
            assert fill["timestamp"] == rows[2]["ts_open"] and fill["bar_index"] == 2, (name, fill)
            assert fill["order"]["id"] == "Long" and fill["order"]["leg"] == "entry", (name, fill)
            assert fill["order"]["action"] == "buy" and not fill["order"]["reduce_only"], (name, fill)
            assert fill["order"]["contracts"] == 1 and fill["order"]["price"] == 102, (name, fill)
        except AssertionError as failure:
            # Measure every reporter cell, including the controls, before the
            # normal CTest row fails. A failed subprocess includes its raw error.
            failures.append((name, str(failure)))
    assert not failures, failures


# The dates in March 2026 that open bars of several days. The count starts on
# 1 January, and a group that begins on a weekend trades from its Monday.
SEVERAL_DAYS = {"2D": (4, 6, 9, 10, 12, 16, 18, 20, 23), "3D": (2, 5, 9, 11, 16, 17, 20, 23, 26)}
# The first trading date of each month from November 2025. 1 January is a holiday.
MONTHS = ((2025, 11, 3), (2025, 12, 1), (2026, 1, 2), (2026, 2, 2), (2026, 3, 2),
          (2026, 4, 1), (2026, 5, 1), (2026, 6, 1), (2026, 7, 1))


def confirmed_runner_rows(timeframe, first_day):
    # Advance civil trading dates, not elapsed UTC days/weeks. Python's
    # zoneinfo supplies an independent 09:30 New York fixture calendar.
    day = datetime.fromisoformat(first_day).replace(
        hour=9, minute=30, tzinfo=ZoneInfo("America/New_York"))
    days = [day.replace(day=date) for date in SEVERAL_DAYS.get(timeframe, ())]
    if timeframe == "1M":
        days = [day.replace(year=year, month=month, day=date) for year, month, date in MONTHS]
    while len(days) < 9:
        if day.weekday() < 5:
            days.append(day)
        day += timedelta(days={"1W": 7, "2W": 14}.get(timeframe, 1))
    return [dict(ts_open=int(day.timestamp() * 1000), o=100 + index, h=102 + index,
                 l=99 + index, c=101 + index, v=1000) for index, day in enumerate(days)]


def confirmed_runner_values(report, records, rows, split):
    # The unchanged example orders at closes 1/3/5/7; market fills occur
    # at openings 2/4/6/8. Two unit longs earn (104-102)+(108-106)=4,
    # without commission, slippage or currency conversion in this fixture.
    assert report["input_bars_processed"] == report["script_bars_processed"] == 9, report
    assert report["trades_len"] == report["total_trades"] == 2, report
    assert report["net_profit"] == 4 and report["metrics"]["all"]["commission_paid"] == 0, report
    assert len(report["trades"]) == 2, report
    for trade, entry, exit_ in zip(report["trades"], (2, 6), (4, 8)):
        assert trade["entry_time"] == rows[entry]["ts_open"], trade
        assert trade["exit_time"] == rows[exit_]["ts_open"], trade
        assert trade["entry_bar_index"] == entry and trade["exit_bar_index"] == exit_, trade
        assert trade["entry_price"] == 100 + entry and trade["exit_price"] == 100 + exit_, trade
        assert trade["qty"] == 1 and trade["is_long"] == 1 and trade["open_at_end"] == 0, trade
        assert trade["pnl"] == 2 and trade["commission"] == 0, trade
    expected = [(rows[index]["ts_open"], index, leg, side, 1, 100 + index, leg == "exit")
                for index, leg, side in ((2, "entry", "buy"), (4, "exit", "sell"),
                                         (6, "entry", "buy"), (8, "exit", "sell"))
                if index >= split]
    actual = [(row["timestamp"], row["bar_index"], row["order"]["leg"], row["order"]["action"],
               row["order"]["contracts"], row["order"]["price"], row["order"]["reduce_only"])
              for row in records]
    assert actual == expected, (expected, actual)
    for row in records:
        assert row["order"]["entry_incarnation"] > 0, row
        if row["order"]["leg"] == "entry":
            assert row["order"]["id"] == "Long", row


def calendar_ledger_actions(ledger):
    with sqlite3.connect(ledger) as database:
        return [json.loads(row[0]) for row in
                database.execute("SELECT payload FROM events ORDER BY ordinal")]


def prove_confirmed_runner(root, runner, oracle, library):
    # Fri -> Mon is 71/73 h at the March/November change and Thu -> Mon 95 h;
    # consecutive Monday weekly openings are 167/169 h, and 335 h for two weeks.
    # Those count from the year's first Monday: 16 February is 6 weeks after
    # 5 January 2026. 1 December -> 2 January are 32 days. The time of
    # 31 December 1969 is below zero. These are calendar expectations, not
    # values learned from a successful engine run.
    cells = (("1D", "1969-12-31", 24), ("1D", "2026-03-05", 71), ("1D", "2026-10-29", 73),
             ("2D", "2026-03-04", 71), ("3D", "2026-03-02", 95),
             ("1W", "2026-02-23", 167), ("1W", "2026-10-19", 169), ("2W", "2026-02-16", 335),
             ("1M", "2025-11-03", 768))
    for timeframe, first_day, transition_hours in cells:
        target = root / f"confirmed-runner-{timeframe}-{first_day}"
        target.mkdir(parents=True, exist_ok=True)
        rows = confirmed_runner_rows(timeframe, first_day)
        assert rows[2]["ts_open"] - rows[1]["ts_open"] == transition_hours * 3600000
        config = dict(symbol="TEST:EXAMPLE", script_tf=timeframe, timezone="America/New_York",
                      chart_timezone="America/New_York", session="0930-1600:23456",
                      syminfo=[], inputs=[], overrides=[])
        config_path, full = target / "config.json", target / "full.csv"
        config_path.write_text(json.dumps(config))
        write_csv(full, rows)
        batch_path = target / "batch-actions.jsonl"
        batch = checked(oracle_command(oracle, library, full, config_path, batch_path, timeframe))
        batch_actions = actions(batch_path)
        confirmed_runner_values(batch, batch_actions, rows, 0)
        (target / "batch-report.json").write_text(json.dumps(batch))
        commands, prefix_report = {}, None
        for split in (1, 2, 3):
            # Split 2 ends warmup before the change, split 3 after it.
            # Split 1 lets one realtime input commit before the restart,
            # leaving the transition and its pending entry for the next process.
            warmup, feed = target / f"warmup-{split}.csv", target / f"feed-{split}.jsonl"
            write_csv(warmup, rows[:split])
            write_events(feed, [dict(type="bar", bar=bar) for bar in rows[split:]])
            direct_path = target / f"direct-{split}-actions.jsonl"
            direct = checked(oracle_command(oracle, library, warmup, config_path,
                                            direct_path, timeframe) + ["--stream-feed", feed])
            equal(batch, direct, "confirmed calendar batch/direct report")
            equal([action_key(row) for row in batch_actions],
                  [action_key(row) for row in actions(direct_path)], "confirmed calendar batch/direct fills")
            command = [runner, "run", "--strategy", library, "--warmup", warmup,
                       "--feed", feed, "--mode", "bars", "--input-tf", timeframe] + config_args(config)
            commands[split] = command
            ledger = target / f"uninterrupted-{split}.sqlite"
            summary = checked(command + ["--ledger", ledger])
            assert summary["inputs_processed"] == summary["inputs_committed"] == 9 - split, summary
            document = checked([runner, "report", "--ledger", ledger])
            records = calendar_ledger_actions(ledger)
            confirmed_runner_values(document["report"], records, rows, split)
            equal(batch, document["report"], "confirmed calendar batch/runner report")
            equal(batch["trades"], document["closed_trades"], "confirmed calendar closed fills")
            expected = [row for row in batch_actions if row["origin_input_index"] >= split]
            equal([action_key(row) for row in expected],
                  [action_key(row) for row in records], "confirmed calendar live fills")
            if split == 1:
                ledger = target / "restart.sqlite"
                restart = command + ["--ledger", ledger]
                # subprocess.run returns only after this runner has stopped.
                # Its ledger contains one real input, still before the change.
                stopped = checked(restart + ["--max-events", "1"])
                assert stopped["inputs_processed"] == stopped["inputs_committed"] == 1, stopped
                prefix_report = checked([runner, "report", "--ledger", ledger])
                assert prefix_report["report"]["input_bars_processed"] == 2, prefix_report
                assert prefix_report["report"]["trades_len"] == 0, prefix_report
                assert calendar_ledger_actions(ledger) == [], ledger
                with sqlite3.connect(ledger) as database:
                    assert database.execute("SELECT COUNT(*) FROM inputs").fetchone()[0] == 1
                # A new process replays that committed prefix, then crosses DST.
                resumed = checked(restart)
                assert resumed["prefix_skipped"] == 1 and resumed["inputs_processed"] == 7, resumed
                assert resumed["inputs_committed"] == 8, resumed
                recovered = checked([runner, "report", "--ledger", ledger])
                recovered_actions = calendar_ledger_actions(ledger)
                confirmed_runner_values(recovered["report"], recovered_actions, rows, split)
                equal(batch, recovered["report"], "confirmed calendar batch/restarted report")
                equal(document, recovered, "confirmed calendar uninterrupted/restarted report")
                equal(records, recovered_actions, "confirmed calendar uninterrupted/restarted orders and fills")
        assert prefix_report is not None
        # A missing eligible bar of days or weeks is a gap. 09:31 is not an
        # opening. Each failure follows one valid committed pre-change input;
        # neither may append an input, action, fill or report to that prefix.
        for name, wrong in (("missing-session", rows[3]),
                            ("misaligned", dict(rows[2], ts_open=rows[2]["ts_open"] + 60000))):
            feed, ledger = target / f"{name}.jsonl", target / f"{name}.sqlite"
            write_events(feed, [dict(type="bar", bar=rows[1]), dict(type="bar", bar=wrong)])
            command = commands[1].copy()
            command[command.index("--feed") + 1] = feed
            result = subprocess.run(list(map(str, command + ["--ledger", ledger])),
                                    text=True, capture_output=True)
            (target / f"{name}.log").write_text(result.stdout + result.stderr)
            require_refusal(result, "pineforge-live: input bar cadence must follow the configured input timeframe and session calendar")
            with sqlite3.connect(ledger) as database:
                assert database.execute("SELECT COUNT(*) FROM inputs").fetchone()[0] == 1
            equal(prefix_report, checked([runner, "report", "--ledger", ledger]),
                  "confirmed calendar refused input preserves report")
            assert calendar_ledger_actions(ledger) == [], name


def prove_weekend_bars(root, runner, library):
    # Hours that name no days mean Monday to Friday, but a feed can hold weekend
    # bars and the runner takes them. Hours that name their days refuse them.
    # Each day is its first open and its number of bars; 2025-01-10 is a Friday.
    hourly = (("2025-01-09T17:00", 23), ("2025-01-10T17:00", 23),
              ("2025-01-11T17:00", 23), ("2025-01-12T17:00", 23))
    special_sunday = (("2025-01-10T09:15", 25), ("2025-01-12T09:15", 2), ("2025-01-13T09:15", 1))
    # The same chart bars in three parts each. By the usual week each part of the Sunday's is a day's last bar.
    # Every feed says at its end that nothing more trades, so one that ends on the Sunday has that chart bar, too.
    sunday_parts = tuple((first, 3 * count) for first, count in special_sunday)
    for name, session, timeframe, input_tf, days, admitted in (
            ("every-day", "1700-1600", "60", "60", hourly, True),
            ("named-days", "1700-1600:23456", "60", "60", hourly, False),
            ("special-sunday", "0915-1530", "15", "15", special_sunday, True),
            ("sunday-parts", "0915-1530", "15", "5", sunday_parts, True),
            ("sunday-ends", "0915-1530", "15", "5", sunday_parts[:2], True)):
        target = root / f"weekend-{name}"
        target.mkdir(parents=True, exist_ok=True)
        minutes = int(input_tf)
        rows = []
        for first, count in days:
            opening = datetime.fromisoformat(first).replace(tzinfo=ZoneInfo("UTC"))
            for index in range(count):
                stamp = opening + index * timedelta(minutes=minutes)
                rows.append(dict(ts_open=int(stamp.timestamp() * 1000), o=100, h=102, l=99, c=101, v=1000))
        config = dict(symbol="TEST:EXAMPLE", script_tf=timeframe, timezone="UTC", chart_timezone="UTC",
                      session=session, syminfo=[], inputs=[], overrides=[])
        warmup, feed, ledger = target / "warmup.csv", target / "feed.jsonl", target / "run.sqlite"
        # The first bar pushed is Friday's last.
        split = sum(count for first, count in days if first < "2025-01-10T12:00") - 1
        write_csv(warmup, rows[:split])
        ends = dict(type="time", ts=rows[-1]["ts_open"] + minutes * 60000)
        write_events(feed, [*(dict(type="bar", bar=bar) for bar in rows[split:]), ends])
        command = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed,
                   "--ledger", ledger, "--mode", "bars", "--input-tf", input_tf] + config_args(config)
        if admitted:
            summary = checked(command)
            assert summary["inputs_processed"] == summary["inputs_committed"] == len(rows) - split + 1, (name, summary)
            report = checked([runner, "report", "--ledger", ledger])["report"]
            charts = len(rows) * minutes // int(timeframe)
            assert report["script_bars_processed"] == charts, (name, report["script_bars_processed"])
            continue
        result = subprocess.run(list(map(str, command)), text=True, capture_output=True)
        require_refusal(result, "pineforge-live: input bar cadence must follow the configured input timeframe and session calendar")
        with sqlite3.connect(ledger) as database:
            assert database.execute("SELECT COUNT(*) FROM inputs").fetchone()[0] == 1, name

    # A Sunday that trades belongs to its week. Only Sunday's bar reaches 110 and closes at 109.
    # expectation corrected: a week from daily bars holds the Sunday in every run -> in one that is told of the Sunday
    # with its hours. Without them the bar is taken and is in no week, which the run says, because "A chart bar ends
    # with the last finer bar of its last date, a Friday's too when the hours name no days" (runner/README.md, "Finer
    # bars").
    target = root / "weekend-week-parts"
    target.mkdir(parents=True, exist_ok=True)
    config = dict(config_for("W"), session="0915-1530", syminfo=[], overrides=[])
    warmup, feed = target / "warmup.csv", target / "feed.jsonl"
    base = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed,
            "--mode", "bars", *config_args(config)]
    sunday = ["--syminfo", "session_corrections=20250119=0915-1530"]

    def daily(day):
        opening = datetime(2025, 1, day, 9, 15, tzinfo=ZoneInfo("UTC"))
        return dict(ts_open=int(opening.timestamp() * 1000), o=100, h=102, l=99, c=101, v=1000)

    # Five weekdays in the first week, five and a Sunday in the second. Each day adds 1000.
    days = [daily(day) for day in (6, 7, 8, 9, 10, 13, 14, 15, 16, 17, 19)]
    days[-1].update(h=110, c=109)
    whole = [dict(daily(6), v=5000), dict(daily(13), h=110, c=109, v=6000)]
    # Either quiet time or Monday's first bar ends the week. Monday itself is
    # part of the next, unfinished week and must not change Sunday's close.
    quiet = dict(type="time", ts=daily(20)["ts_open"])
    monday = dict(type="bar", bar=daily(20))
    reports = []
    for name, input_tf, history, live, end, told in (
            ("whole", "W", whole[:1], whole[1:], quiet, sunday),
            ("week-parts", "D", days[:-2], days[-2:], quiet, sunday),
            ("warm-friday", "D", days[:-1], days[-1:], monday, sunday),
            ("untold", "D", days[:-2], days[-2:], quiet, [])):
        ledger = target / f"{name}.sqlite"
        write_csv(warmup, history)
        write_events(feed, [*(dict(type="bar", bar=bar) for bar in live), end])
        result = subprocess.run(list(map(str, [*base, *told, "--input-tf", input_tf, "--ledger", ledger])),
                                text=True, capture_output=True)
        assert result.returncode == 0, (name, result.stderr)
        assert ("bars_in_no_chart_bar: " in result.stderr) == (name == "untold"), (name, result.stderr)
        summary = json.loads(result.stdout)
        assert summary["inputs_processed"] == summary["inputs_committed"] == len(live) + 1, (name, summary)
        report = of_chart_bars(checked([runner, "report", "--ledger", ledger])["report"])
        assert report["script_bars_processed"] == len(whole), (name, report["script_bars_processed"])
        reports.append(report)
    equal(reports[0], reports[1], "weekly close with Sunday in the feed")
    equal(reports[0], reports[2], "weekly close with Friday in the warmup")

    # Friday the 17th, listed as off, opens the next week's bar, and a Saturday behind it goes on with that.
    traded = [daily(day) for day in (6, 7, 8, 9, 10, 13, 14, 15, 16, 17, 18, 20, 21, 22, 23, 24)]
    traded[10].update(h=110, c=109)
    whole = [dict(daily(6), v=5000), dict(daily(13), v=4000), dict(daily(17), h=110, v=7000)]
    reports = []
    for input_tf, history, live in (("W", whole[:1], whole[1:]), ("D", traded[:6], traded[6:])):
        ledger = target / f"day-off-{input_tf}.sqlite"
        write_csv(warmup, history)
        write_events(feed, [*(dict(type="bar", bar=bar) for bar in live), dict(type="time", ts=daily(27)["ts_open"])])
        checked(base + ["--syminfo", "session_holidays=20250117", "--input-tf", input_tf, "--ledger", ledger])
        reports.append(of_chart_bars(checked([runner, "report", "--ledger", ledger])["report"]))
    assert reports[0]["script_bars_processed"] == len(whole), reports[0]["script_bars_processed"]
    equal(reports[0], reports[1], "weekly bar that a day off opens, with a Saturday behind it")

    # Sunday can follow Friday without a Saturday. It cannot replace Friday.
    write_csv(warmup, days[:-2])
    write_events(feed, [dict(type="bar", bar=days[-1])])
    result = subprocess.run(list(map(str, base + ["--input-tf", "D", "--ledger", target / "gap.sqlite"])),
                            text=True, capture_output=True)
    require_refusal(result, "pineforge-live: input bar cadence must follow the configured input timeframe "
                            "and session calendar: the first missing bar opens at 2025-01-17 09:15 (UTC)")


def prove_weekend_close(root, runner, library):
    # The status file gives the end of the last bar. A bar of a special Sunday ends as on any other
    # day: after its 15 minutes, and a daily bar with the day's close.
    for timeframe, opens, close in (
            ("15", ("2025-01-10T15:00", "2025-01-10T15:15", "2025-01-12T09:15"), "2025-01-12T09:30"),
            ("D", ("2025-01-09T09:15", "2025-01-10T09:15", "2025-01-12T09:15"), "2025-01-12T15:30")):
        target = root / f"weekend-close-{timeframe}"
        target.mkdir(parents=True, exist_ok=True)
        *stamps, closing = [int(datetime.fromisoformat(text).replace(tzinfo=ZoneInfo("UTC")).timestamp() * 1000)
                            for text in (*opens, close)]
        bars = [dict(ts_open=stamp, o=100, h=102, l=99, c=101, v=1000) for stamp in stamps]
        config = dict(symbol="TEST:EXAMPLE", script_tf=timeframe, timezone="UTC", chart_timezone="UTC",
                      session="0915-1530", syminfo=[], inputs=[], overrides=[])
        warmup, feed, status = target / "warmup.csv", target / "feed.jsonl", target / "status.json"
        write_csv(warmup, bars[:1])
        write_events(feed, [dict(type="bar", bar=bar) for bar in bars[1:]])
        checked([runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--mode", "bars",
                 "--ledger", target / "run.sqlite", "--status-file", status] + config_args(config))
        metrics = json.loads(status.read_text())["metrics"]
        assert metrics["source_timestamp_ms"] == closing, (timeframe, closing, metrics)


def prove_parts_of_listed_days(root, runner, oracle, library, saturday=()):
    # A chart bar that is made of 15-minute bars ends with the last one that the listed days leave in
    # it, not with the next day's first: it is there with the whole chart bar of another run, at the
    # short day's end and at the feed's. The 14th ends at 12:00 and the 15th has no bars. The 17th is
    # listed as off, too, and trades all the same, with a pause: nobody knows there which bar is the last.
    # The last run learns of the days at its second start. Until then the 14th's last chart bar has to
    # wait. That start ends it and records the input behind it anew, and the third one finds the ledger of
    # a run that knew the days from the start.
    # A backtest over the 15-minute bars has the same chart bars and trades, and so have trades that
    # make the days behind a history of daily bars.
    # expectation corrected: the whole reports of the runs on chart bars and on 15-minute bars alike -> their
    # chart bars and trades alike, because the strategy gets the finer bars themselves (runner/README.md, "Finer
    # bars").
    # expectation corrected: on the daily chart a bar for the 17th and one for the 20th -> one bar of
    # both, because docs/pages/timeframes.md gives trading on a date that is off to the next trading date.
    # With a `saturday` that trades, which no list has, that next date is the 18th. In front of it the 17th
    # trades to its usual close: a live run asks for the bars that a weekday lacks before a weekend's.
    config = dict(symbol="TEST:EXAMPLE", timezone="America/New_York", chart_timezone="UTC", session="0930-1600",
                  inputs=[], overrides=[])
    lists = [["session_corrections", "20250114=0930-1200"], ["session_holidays", "20250115"],
             ["session_holidays", "20250117"]]
    parts = []
    for day, quarters in ((13, range(26)), (14, range(10)), (16, range(26)),
                          (17, [*range(4), *range(8, 26 if saturday else 12)]),
                          *saturday, (20, range(26)), (21, range(26))):
        opening = datetime(2025, 1, day, 9, 30, tzinfo=ZoneInfo(config["timezone"]))
        parts.append([dict(ts_open=int((opening + index * timedelta(minutes=15)).timestamp() * 1000),
                           o=100 + index, h=102 + index, l=99 + index, c=101 + index, v=1000)
                      for index in quarters])
    for timeframe, width, trading_days in (("60", 4, parts),
                                           ("D", 60, [*parts[:3], parts[3] + parts[4], *parts[5:]])):
        whole = [[dict(day[start], h=group[-1]["h"], c=group[-1]["c"], v=1000 * len(group))
                  for start in range(0, len(day), width) for group in [day[start:start + width]]]
                 for day in trading_days]
        reports = []
        for input_tf, days, known in ((timeframe, whole, lists), ("15", parts, lists), ("15", parts, [])):
            target = root / f"listed-parts-{timeframe}-{input_tf}-{len(known)}"
            target.mkdir(parents=True, exist_ok=True)
            warmup, feed, ledger = target / "warmup.csv", target / "feed.jsonl", target / "run.sqlite"
            write_csv(warmup, days[0])
            write_events(feed, [dict(type="bar", bar=bar) for day in days[1:] for bar in day])
            command = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--ledger", ledger,
                       "--mode", "bars", "--input-tf", input_tf]
            for syminfo, stop in ((known, ["--max-events", len(days[1])]), (lists, []), (lists, [])):
                checked(command + config_args(dict(config, script_tf=timeframe, syminfo=syminfo)) + stop)
                reports.append(checked([runner, "report", "--ledger", ledger])["report"])
        equal(list(map(of_chart_bars, reports[:3])), list(map(of_chart_bars, reports[3:6])),
              f"{timeframe} chart bars whole/in parts")
        equal(reports[4:6], reports[7:], f"{timeframe} chart bars, days listed from the start/later")

        def bars_and_trades(report):
            assert report["trades_len"] > 0, (timeframe, report)
            return {name: report[name] for name in ("script_bars_processed", "equity_curve", "trades")}

        target = root / f"listed-parts-{timeframe}-backtest"
        target.mkdir(parents=True, exist_ok=True)
        listed = dict(config, script_tf=timeframe, syminfo=lists)
        config_path, full = target / "config.json", target / "full.csv"
        config_path.write_text(json.dumps(listed))
        write_csv(full, sum(parts, []))
        backtest = checked([oracle, library, full, timeframe, target / "actions.jsonl", "--input-tf", "15",
                            "--distribution", "3", "--config", config_path])
        equal(bars_and_trades(backtest), bars_and_trades(reports[2]), f"{timeframe} chart bars backtest/live")
        if timeframe != "D":
            continue
        # The time is said at each day's close, also on the 17th. That bar goes on with the next day.
        trades, sequence = [], 0
        for day in parts[3:]:
            for bar in day:
                for index, price in enumerate("ohlc"):
                    sequence += 1
                    trades.append(dict(type="tick", ts=bar["ts_open"] + index * 240000, seq=sequence,
                                       price=bar[price], qty=250))
            trades.append(dict(type="time", ts=day[0]["ts_open"] + 26 * 900000))
        warmup, feed, ledger = target / "warmup.csv", target / "feed.jsonl", target / "run.sqlite"
        write_csv(warmup, sum(whole[:3], []))
        write_events(feed, trades)
        checked([runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--ledger", ledger,
                 "--mode", "ticks"] + config_args(listed))
        report = checked([runner, "report", "--ledger", ledger])["report"]
        equal(bars_and_trades(backtest), bars_and_trades(report), "D chart bars backtest/live trades")


def prove_first_days(root, runner, library):
    # A week or a month that begins with a listed day off carries the opening of its next day, as a
    # whole bar and as one that is made of daily bars: the chart bars and the trades are the same. Here that
    # is the chart's fifth bar, and the first trade ends at its opening.
    # The daily input stops on Friday, even at the end of the warmup.
    config = dict(symbol="TEST:EXAMPLE", timezone="America/New_York", chart_timezone="UTC", session="0930-1600:23456",
                  syminfo=[["session_holidays", "20250101"], ["session_holidays", "20250120"]],
                  inputs=[], overrides=[])
    monday = datetime(2024, 9, 2, 9, 30, tzinfo=ZoneInfo(config["timezone"]))
    days = [day for day in (monday + timedelta(days=count) for count in range(180))
            if day.weekday() < 5 and f"{day:%Y%m%d}" not in ("20250101", "20250120")]
    for timeframe, first, period in (("M", "20240902", "%Y-%m"), ("W", "20241223", "%G-%V")):
        groups = {}
        for day in days:
            if f"{day:%Y%m%d}" >= first:
                groups.setdefault(day.strftime(period), []).append(
                    dict(ts_open=int(day.timestamp() * 1000), o=100 + day.day, h=102 + day.day, l=99 + day.day,
                         c=101 + day.day, v=1000))
        parts = list(groups.values())
        whole = [[dict(group[0], h=max(bar["h"] for bar in group), l=min(bar["l"] for bar in group),
                       c=group[-1]["c"], v=1000 * len(group))] for group in parts]
        for known in (1, 5):
            reports = []
            for input_tf, bars in ((timeframe, whole), ("D", parts)):
                target = root / f"first-days-{timeframe}-{input_tf}-{known}"
                target.mkdir(parents=True, exist_ok=True)
                warmup, feed, ledger = target / "warmup.csv", target / "feed.jsonl", target / "run.sqlite"
                write_csv(warmup, sum(bars[:known], []))
                write_events(feed, [dict(type="bar", bar=bar) for bar in sum(bars[known:], [])])
                checked([runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--ledger", ledger,
                         "--mode", "bars", "--input-tf", input_tf] + config_args(dict(config, script_tf=timeframe)))
                reports.append(checked([runner, "report", "--ledger", ledger])["report"])
            assert reports[0]["trades"][0]["exit_time"] == whole[4][0]["ts_open"], reports[0]["trades"]
            # expectation corrected: the whole reports alike -> their chart bars and trades alike, because the
            # strategy gets the daily bars themselves (runner/README.md, "Finer bars").
            equal(*map(of_chart_bars, reports), f"{timeframe} chart bars whole/in days")


def prove_days_stamped_elsewhere(root, runner, oracle, library):
    # A feed stamps its days and weeks as its source does: where the night in front of the day opens, at the opening by
    # day, at midnight by the exchange's clock or by UTC, or at the close. The night of a Monday can also be on Sunday's
    # evening, whatever the hours say. The program takes each kind that a backtest takes, also where the clocks change,
    # and gives its report. A bar that doesn't come is named by the opening of its trading, wherever the feed stamps it.
    chicago = ZoneInfo("America/Chicago")

    def at(day, hour, minute=0, zone=chicago):
        return int((day + timedelta(hours=hour, minutes=minute)).replace(tzinfo=zone).timestamp() * 1000)

    def night(first, last):  # Monday's opens on Friday's evening
        return at(first - timedelta(days=1 if first.weekday() else 3), 19)

    stamps = {"night": night, "evening-before": lambda first, last: at(first - timedelta(days=1), 19),
              "day": lambda first, last: at(first, 8, 30), "midnight": lambda first, last: at(first, 0),
              "midnight-utc": lambda first, last: at(first, 0, zone=ZoneInfo("UTC")),
              "close": lambda first, last: at(last, 13, 20)}
    weekdays = [day for day in (datetime(2024, 1, 8) + timedelta(days=count) for count in range(96 * 7))
                if day.weekday() < 5]
    for timeframe, length in (("D", 1), ("W", 5)):
        config = dict(config_for(timeframe), timezone="America/Chicago", session="0830-1320,1900-0745:23456")
        spans = [(weekdays[index], weekdays[index + length - 1]) for index in range(0, 96 * length, length)]
        for name, stamp in stamps.items():
            target = root / f"stamped-{timeframe}-{name}"
            target.mkdir(parents=True, exist_ok=True)
            full, warmup, feed, config_path = (target / file for file in ("full.csv", "warmup.csv", "feed.jsonl",
                                                                          "config.json"))
            rows = [dict(bar, ts_open=stamp(*span)) for bar, span in zip(chart_rows("D"), spans)]
            write_csv(full, rows)
            write_csv(warmup, rows[:24])
            config_path.write_text(json.dumps(config))
            batch = checked(oracle_command(oracle, library, full, config_path, target / "actions.jsonl", timeframe))
            assert batch["trades_len"] > 0, (timeframe, name, "vacuous batch")
            command = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--mode", "bars",
                       *config_args(config), "--ledger"]
            write_events(feed, [dict(type="bar", bar=bar) for bar in rows[24:]])
            # It is stopped behind the seventh bar and started again.
            ledger = target / "run.sqlite"
            checked(command + [ledger, "--max-events", "7"])
            with sqlite3.connect(ledger) as database:
                assert database.execute("SELECT COUNT(*) FROM inputs").fetchone()[0] == 7, (timeframe, name)
            summary = checked(command + [ledger])
            assert summary["prefix_skipped"] == 7 and summary["inputs_processed"] == len(rows) - 24 - 7, summary
            equal(batch, checked([runner, "report", "--ledger", ledger])["report"],
                  f"{timeframe} bars stamped at the {name}: backtest/live")
            write_events(feed, [dict(type="bar", bar=bar) for bar in (rows[24], rows[26])])
            result = subprocess.run(list(map(str, command + [target / "gap.sqlite"])), text=True, capture_output=True)
            missing = datetime.fromtimestamp(night(*spans[25]) / 1000, chicago)
            require_refusal(result, "pineforge-live: input bar cadence must follow the configured input timeframe and "
                                    f"session calendar: the first missing bar opens at {missing:%Y-%m-%d %H:%M} "
                                    "(America/Chicago)")


def prove_listed_days(root, runner, oracle, library):
    # A run goes on after a short day and a day off that it lists. Without the
    # lists both refusals, the engine's and the runner's, name the first missing
    # bar by the clock of the exchange, and the fields that take such days.
    # 2025-01-13 is a Monday. The 14th ends at 12:00 and the 15th has no bars.
    # A list excuses missing bars. One that comes behind the 14th's end is taken.
    # On a chart of an hour the bar of 11:30 has ended there. So those of 12:00 and
    # 12:15 are in no chart bar, and that of 13:00 makes one of its own.
    # expectation corrected: a notice of the runner names the first one -> the run's warning
    # bars_in_no_chart_bar does (docs/pages/report-schema.md).
    # expectation corrected: "add a day off to the run's session_holidays" -> the date in session_corrections, because
    # a session_holidays of one's own takes the place of a market profile's whole list, and the entries of
    # session_corrections are joined (docs/pages/configuration.md).
    def missing(date, opens):
        return (f": the first missing bar opens at {date} {opens} (America/New_York). If the market was closed, call "
                "stream_advance_time with the opening time of your next bar, or name the date in the run's "
                "session_corrections, beside all other days off and short days, also those of the same year ahead of "
                f"your first bar, such as 1 January: a day off as {date.replace('-', '')}=DAYOFF, a short day with its "
                "hours.")

    rows = []
    for first, count in (("2025-01-13T09:30", 26), ("2025-01-14T09:30", 10), ("2025-01-16T09:30", 26)):
        opening = datetime.fromisoformat(first).replace(tzinfo=ZoneInfo("America/New_York"))
        rows += [dict(ts_open=int((opening + index * timedelta(minutes=15)).timestamp() * 1000),
                      o=100, h=102, l=99, c=101, v=1000) for index in range(count)]
    late = [dict(rows[26], ts_open=rows[26]["ts_open"] + index * 900000) for index in (10, 11, 14)]
    known = [["session_corrections", "20250114=0930-1200"], ["session_holidays", "20250115"]]
    beside = rows[:36] + late + rows[36:]
    for name, session, lists, bars, timeframe, charts in (
            ("listed", "0930-1600", known, rows, "15", len(rows)),
            ("late-bars", "0930-1600:23456", known, beside, "15", len(beside)),
            ("late-bars-by-hour", "0930-1600:23456", known, beside, "60", 7 + 3 + 1 + 7),
            ("not-listed", "0930-1600", [], rows, "15", None)):
        target = root / f"days-{name}"
        target.mkdir(parents=True, exist_ok=True)
        config = dict(symbol="TEST:EXAMPLE", script_tf=timeframe, timezone="America/New_York", chart_timezone="UTC",
                      session=session, syminfo=lists, inputs=[], overrides=[])
        warmup, feed, ledger = target / "warmup.csv", target / "feed.jsonl", target / "run.sqlite"
        write_csv(warmup, bars[:26])
        write_events(feed, [dict(type="bar", bar=bar) for bar in bars[26:]])
        command = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed,
                   "--ledger", ledger, "--mode", "bars", "--input-tf", "15"] + config_args(config)
        if lists:
            result = subprocess.run(list(map(str, command)), text=True, capture_output=True)
            assert result.returncode == 0, (name, result.stdout, result.stderr)
            named = [line for line in result.stderr.splitlines() if "bars_in_no_chart_bar: " in line]
            assert len(named) == (timeframe == "60"), (name, result.stderr)
            assert all("(first_day: 2025-01-14, first_time: 12:00)" in line for line in named), (name, result.stderr)
            summary = json.loads(result.stdout)
            assert summary["inputs_processed"] == summary["inputs_committed"] == len(bars) - 26, (name, summary)
            report = checked([runner, "report", "--ledger", ledger])["report"]
            assert report["script_bars_processed"] == charts, (name, report["script_bars_processed"])
            continue
        config_path = target / "config.json"
        config_path.write_text(json.dumps(config))
        direct = oracle_command(oracle, library, warmup, config_path, target / "actions.jsonl", "15")
        result = subprocess.run(list(map(str, direct + ["--stream-feed", feed])), text=True, capture_output=True)
        assert result.returncode == 1, result.stderr
        assert "native stream has an in-session gap" + missing("2025-01-14", "12:00") in result.stderr, result.stderr
        result = subprocess.run(list(map(str, command)), text=True, capture_output=True)
        require_refusal(result, "pineforge-live: input bar cadence must follow the configured input timeframe "
                                "and session calendar" + missing("2025-01-14", "12:00"))

    # Nobody has to know a short day or a day off when the run begins, here on the short day
    # itself. The run stops at the next bar, and its ledger goes on with the longer list, as if
    # the list had named the days from the start. A list that changes a day gone by is refused.
    target = root / "days-known-later"
    target.mkdir(parents=True, exist_ok=True)
    warmup, feed = target / "warmup.csv", target / "feed.jsonl"
    write_csv(warmup, rows[:30])
    write_events(feed, [dict(type="bar", bar=bar) for bar in rows[30:]])
    short, off = ["session_corrections", "20250114=0930-1200"], ["session_holidays", "20250115"]

    def start(name, *lists):
        return [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed,
                "--ledger", target / name, "--mode", "bars"] + config_args(dict(config, syminfo=lists))

    def refused(lists, inputs, refusal):
        result = subprocess.run(list(map(str, start("later.sqlite", *lists))), text=True, capture_output=True)
        require_refusal(result, "pineforge-live: " + refusal)
        with sqlite3.connect(target / "later.sqlite") as database:
            assert database.execute("SELECT COUNT(*) FROM inputs").fetchone()[0] == inputs, lists

    gap = "input bar cadence must follow the configured input timeframe and session calendar"
    refused([], 6, gap + missing("2025-01-14", "12:00"))
    refused([short], 6, gap + missing("2025-01-15", "09:30"))
    refused([short, ["session_holidays", "20250113"]], 6, "native ledger deployment identity or schema mismatch")
    summary = checked(start("later.sqlite", short, off))
    assert summary["prefix_skipped"] == 6 and summary["inputs_processed"] == 26, summary
    refused([short, off, ["session_holidays", "20250114"]], 32, "native replay state/action count mismatch")
    assert checked(start("listed.sqlite", short, off))["inputs_processed"] == 32
    equal(*(checked([runner, "report", "--ledger", target / name]) for name in ("listed.sqlite", "later.sqlite")),
          "days listed from the start/later")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("runner")
    parser.add_argument("oracle")
    parser.add_argument("library")
    parser.add_argument("--probe", action="store_true")
    parser.add_argument("--output-dir", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="chart-calendar-") as temporary:
        root = args.output_dir or Path(temporary)
        root.mkdir(parents=True, exist_ok=True)
        receipts = []
        def verify_cell(cell):
            return prove(root, args.runner, args.oracle, args.library, cell, args.probe)
        with ThreadPoolExecutor(max_workers=4) as workers:
            for result in workers.map(verify_cell, cells()):
                receipts.extend(result)
        prove_confirmed_reporter(root, args.oracle, args.library)
        prove_confirmed_runner(root, args.runner, args.oracle, args.library)
        prove_weekend_bars(root, args.runner, args.library)
        prove_weekend_close(root, args.runner, args.library)
        prove_parts_of_listed_days(root, args.runner, args.oracle, args.library)
        prove_parts_of_listed_days(root / "saturday", args.runner, args.oracle, args.library, [(18, range(26))])
        prove_first_days(root, args.runner, args.library)
        prove_days_stamped_elsewhere(root, args.runner, args.oracle, args.library)
        prove_listed_days(root, args.runner, args.oracle, args.library)
        (root / "matrix.json").write_text(json.dumps(receipts, indent=2))
    print("chart-calendar boundary probe complete" if args.probe else "chart-calendar contract PASS", flush=True)


if __name__ == "__main__":
    main()
