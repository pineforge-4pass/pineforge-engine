"""Chart-clock warmup, confirmed bars and minute/chart tick-boundary proofs."""
import argparse
from datetime import datetime, timedelta
import hashlib
import json
import math
import os
from pathlib import Path
import sqlite3
import subprocess
import tempfile
from zoneinfo import ZoneInfo

from native_live_report_e2e import action_key, equal, write_csv


def checked(command):
    result = subprocess.run(list(map(str, command)), text=True, capture_output=True)
    assert result.returncode == 0, (command, result.returncode, result.stdout, result.stderr)
    return json.loads(result.stdout)


# Expectation corrected (#1161): run() in runner/main.cpp names the N = 0 default on stderr for a library that
# cannot report backtest_fill_limits_assumption. It is a notice, not a refusal.
FILL_LIMITS_NOTICE = ("pineforge-live: notice: compiled strategy cannot report backtest_fill_limits_assumption; "
                      "taking backtest_fill_limits_assumption as 0")
# Expectation corrected: before its first new input a run names the open lots (runner/README.md, "Warmup and
# feeds"). That line is a notice, not a refusal.
HELD_NOTICE = "pineforge-live: notice: before the first new input the strategy holds "


def require_refusal(result, prefix):
    errors = [line for line in result.stderr.splitlines()
              if line.startswith("pineforge-live: ") and not line.startswith("pineforge-live: warning: ")
              and line != FILL_LIMITS_NOTICE and not line.startswith(HELD_NOTICE)]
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


def oracle_command(oracle, library, csv, config_path, action_path, timeframe):
    return [oracle, library, csv, timeframe, action_path, "--input-tf", timeframe,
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
        for explicit in (False, True):
            ledger = root / f"{timeframe}-{session}-{mode}-{minute_boundaries}-{explicit}.sqlite"
            command = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed,
                       "--ledger", ledger, "--mode", mode] + config_args(config)
            if explicit:
                command += ["--input-tf", timeframe]
            if mode == "bars" and timeframe == "15" and not session and not explicit:
                checked(command + ["--max-events", "7"])
                with sqlite3.connect(ledger) as database:
                    assert database.execute("SELECT COUNT(*) FROM inputs").fetchone()[0] == 7
            checked(command)
            report = checked([runner, "report", "--ledger", ledger])
            equal(direct, report["report"], "chart runner/direct stream")
            with sqlite3.connect(ledger) as database:
                actual = [json.loads(row[0]) for row in database.execute("SELECT payload FROM events ORDER BY ordinal")]
            expected = [row for row in actions(direct_actions) if row["origin_input_index"] >= split]
            assert expected and actual, "vacuous live actions"
            equal([action_key(row) for row in expected], [action_key(row) for row in actual], "live actions")
            checked(command)
            equal(report, checked([runner, "report", "--ledger", ledger]), "recovery")
        print(f"CHART runner script={timeframe} mode={mode}: report/actions BITWISE IDENTICAL; replay IDENTICAL", flush=True)


def refusals(root, runner, library):
    warmup, feed = root / "refusal.csv", root / "empty.jsonl"
    write_csv(warmup, chart_rows("15")[:24])
    feed.write_text("")
    base = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed,
            "--script-tf", "15", "--symbol", "TEST:EXAMPLE", "--mode", "bars"]
    for mode in ("bars", "ticks"):
        ledger = root / f"refused-{mode}.sqlite"
        command = base[:-1] + [mode, "--input-tf", "1", "--ledger", ledger]
        result = subprocess.run(list(map(str, command)), text=True, capture_output=True)
        require_refusal(result, "pineforge-live: chart delivery refuses --input-tf 1 with --script-tf 15;")
        assert not ledger.exists() and not Path(str(ledger) + ".lock").exists()
    for timeframe in ("D", "W"):
        write_csv(warmup, chart_rows(timeframe, timezone="America/New_York")[:24])
        for timezone in ("America/New_York", "US/Eastern", "EST5EDT", "EST5EDT,M3.2.0,M11.1.0"):
            for mode in ("bars", "ticks"):
                ledger = root / f"dst-{timeframe}-{timezone.replace('/', '-')}-{mode}.sqlite"
                command = [runner, "run", "--strategy", library, "--warmup", warmup,
                           "--feed", feed, "--ledger", ledger, "--mode", mode,
                           "--script-tf", timeframe, "--symbol", "TEST:EXAMPLE", "--timezone", timezone]
                result = subprocess.run(list(map(str, command)), text=True, capture_output=True)
                if mode == "bars":
                    # expectation corrected: refusal -> admission, because New York calendar
                    # successors allow 71/73 h weekday weekends and 167/169 h weeks.
                    assert result.returncode == 0, (command, result.stdout, result.stderr)
                    assert "daily/weekly chart delivery on a daylight-saving calendar is not supported yet" not in result.stderr
                    assert ledger.exists()
                else:
                    assert result.returncode == 1, (command, result.stdout, result.stderr)
                    require_refusal(result, "pineforge-live: daily/weekly chart delivery on a daylight-saving calendar is not supported yet;")
                    assert not ledger.exists() and not Path(str(ledger) + ".lock").exists()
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
    # A ledger of one-minute input under this chart belongs to another deployment (runner/README.md,
    # "Upgrading from 1-minute input"): it is refused and keeps its identity.
    feed.write_text("")
    for mode in ("bars", "ticks"):
        ledger = root / f"legacy-{mode}.sqlite"
        command = base[:-1] + [mode, "--ledger", ledger]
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
        command = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed,
                   "--script-tf", "D", "--symbol", "TEST:EXAMPLE", "--mode", "bars",
                   "--timezone", "Bad/Zone", "--ledger", ledger]
        result = subprocess.run(list(map(str, command)), text=True, capture_output=True,
                                env={**os.environ, "TZDIR": str(tzdir)})
        require_refusal(result, "pineforge-live: chart timezone rules cannot be inspected")
        assert not ledger.exists() and not Path(str(ledger) + ".lock").exists()


def minute_refusals(root, runner, library):
    """A chart of one minute keeps the rule of every other chart (runner/README.md, "Pine strategies use
    chart-timeframe input"), and the refusal names the first minute of the closed market."""
    minutes = chart_rows("1", True)[:20]  # Friday from 09:30 to 09:49, all its trading minutes.
    closing = minutes[-1]["ts_open"] + 60000
    closed = {**minutes[-1], "ts_open": closing}
    around = chart_rows("1")[:24]
    early = {**around[22], "ts_open": around[22]["ts_open"] - 30000}
    cadence = "input bar cadence must follow the configured input timeframe and session calendar: "
    warmup, feed = root / "minute.csv", root / "minute.jsonl"

    def run(name, session, warm, live):
        ledger = root / f"minute-{name}.sqlite"
        write_csv(warmup, warm)
        write_events(feed, [dict(type="bar", bar=bar) for bar in live])
        command = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed,
                   "--ledger", ledger, "--mode", "bars"] + config_args(config_for("1", session))
        return ledger, subprocess.run(list(map(str, command)), text=True, capture_output=True)

    for name, session, warm, live, text in (
            ("closed-warmup", True, [*minutes, closed], [],
             "native warmup bar is not aligned to the configured calendar; warmup must contain chart bars at the "
             "input timeframe, labelled at session-aware opening times. The market is closed at timestamp "
             f"{closing}. A ledger begun with such a bar cannot go on: begin a new one"),
            ("gap-warmup", False, around[::2], [], "native warmup has an in-session gap"),
            ("closed-feed", True, minutes, [closed], f"{cadence}the market is closed at timestamp {closing}"),
            ("gap-feed", False, around[:22], [around[23]],
             f"{cadence}the first missing bar opens at 2025-01-01 00:22 (UTC). If the market was closed, call "
             "stream_advance_time with the opening time of your next bar, or add a day off to the run's "
             "session_holidays, or a short day with its hours to its session_corrections."),
            ("early-feed", False, around[:22], [early],
             f"{cadence}timestamp {early['ts_open']} does not follow {around[21]['ts_open']}")):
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
    require_refusal(result, f"pineforge-live: {cadence}the market is closed at timestamp {closing} "
                            "(the ledger holds this bar and cannot go on: begin a new one)")
    print("one-minute chart: closed minutes and gaps refused in warmup, feed and ledger PASS", flush=True)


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
    require_refusal(result, "pineforge-live: input bar cadence must follow the configured input timeframe and session "
                            f"calendar: timestamp {rows[23]['ts_open']} does not follow {rows[21]['ts_open']}")
    print("quiet time in bars mode: taken, replayed after a restart, an earlier bar refused PASS", flush=True)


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
            refusals(root, args.runner, args.library)
            minute_refusals(root, args.runner, args.library)
            quiet_time(root, args.runner, args.library)
    print("chart-input contract PASS", flush=True)


if __name__ == "__main__":
    main()
