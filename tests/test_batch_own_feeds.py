# SPDX-License-Identifier: Apache-2.0
"""Chart instrument feeds through the batch runner and image entrypoint."""
import json
import os
from pathlib import Path
import resource
import subprocess
import sys
import tempfile

DOCKER = Path(__file__).resolve().parents[1] / "docker"
sys.path.insert(0, str(DOCKER))
from own_feeds_test import CHART, DAILY, aggregate, csv_text, daily_record, output_rows


def invoke(command, expected=0, limit=None):
    result = subprocess.run(command, capture_output=True, preexec_fn=limit,
                            env=dict(os.environ, PF_BATCH_CLOCK="wall 10 wall 11"))
    if result.returncode != expected:
        raise AssertionError(f"NOT COMPARED: expected exit {expected}, got {result.returncode}: "
                             f"{result.stdout!r} {result.stderr!r}")
    return result.stdout


def entrypoint(runner, module, work, index):
    from test_compile_inventory_pipeline import Box, RUNNER_LOG, put_cpp, run_entrypoint

    # The compiler stub emits a placeholder. Use the built module and request
    # its output columns, leaving the entrypoint's feed arguments intact.
    box = Box(work, runner_script=RUNNER_LOG + """
runner = os.environ["TEST_PINEFORGE_RUN"]
argv[argv.index("--so") + 1] = os.environ["PF_OWN_FEEDS_SO"]
os.execv(runner, [runner, *argv, "--outputs"])
""")
    put_cpp(box)
    (box.indir / "ohlcv.csv").write_text(csv_text(CHART))
    result = run_entrypoint(box, {
        "TEST_PINEFORGE_RUN": str(runner), "PF_OWN_FEEDS_SO": str(module),
        "PINEFORGE_INPUT_TF": "240", "PINEFORGE_SCRIPT_TF": "240",
        "PINEFORGE_SYMBOL_FEEDS": str(index),
    })
    assert result.returncode == 0, (
        f"NOT COMPARED: expected entrypoint exit 0, got {result.returncode}: "
        f"{result.stdout!r} {result.stderr!r}")
    assert output_rows(json.loads(result.stdout))[5::6] == [day[1:] for day in DAILY]


def run(case, runner, module, work):
    chart = work / "chart.csv"
    chart.write_text(csv_text(CHART))
    daily = work / "daily.csv"
    daily.write_text(csv_text(DAILY[:-1] if case == "own_missing_day" else DAILY))
    index = work / "symbol feeds.json"
    doc = {"symbols": {}, "own_feeds": {"D": daily.name}}
    if case == "own_shape":
        doc["own_feeds"] = []
    elif case == "own_dup":
        doc["own_feeds"]["1D"] = daily.name
    elif case == "own_record":
        from pf_bars import convert_csv
        binary = work / "daily.bin"
        convert_csv(daily, binary, symbol="chart", tf="1D", feed=True)
        doc["own_feeds"]["D"] = binary.name
    index.write_text(json.dumps(doc))
    if case == "own_entrypoint":
        return entrypoint(runner, module, work, index)

    command = [runner, "--so", module, "--ohlcv", chart, "--input-tf", "240",
               "--script-tf", "240", "--spill-dir", work, "--outputs"]
    indexed = command + ["--symbol-feeds", index]
    refusals = {"own_shape": "feeds_not_object", "own_dup": "duplicate_timeframe"}
    if case in refusals:
        failure = json.loads(invoke(indexed, 1))
        assert failure["code"] == "symbol_feeds_refused", failure
        assert failure["args"] == {"reason": refusals[case]}, failure
    elif case == "own_absent":
        supplied = invoke(indexed)
        index.write_text(json.dumps({"symbols": {}, "unrelated": True}))
        absent = invoke(indexed)
        assert absent == invoke(command)
        report = json.loads(absent)
        assert "own_feeds" not in report["applied_runtime"]
        assert output_rows(report)[5::6] == [aggregate(CHART[i:i + 6]) for i in range(0, len(CHART), 6)]
        assert absent != supplied
    elif case == "own_record":
        sink, metadata = work / "report.sink", work / "stdout.json"
        metadata.write_bytes(invoke(indexed + ["--report-sink", sink, "--run-id", "daily"]))
        report = json.loads(invoke([sys.executable, "-I", "-B", "-S", DOCKER / "pineforge_sink_to_json.py",
                                    "--in", sink, "--stdout-json", metadata, "--out", "-",
                                    "--max-bytes", str(sink.stat().st_size), "--run-id", "daily"]))
        runtime = report["applied_runtime"]
        assert runtime.get("own_feeds") == daily_record(), runtime
        assert "symbol_feeds" not in runtime
        assert report["fingerprint"]["provenance"]["runtime"] == runtime
    elif case == "own_week":
        rows = output_rows(json.loads(invoke(indexed + ["--inputs", '{"period":"1W"}'])))
        assert [row for row in rows if row[0] is not None] == [aggregate(DAILY[:7])]
    elif case == "own_missing_day":
        rows = output_rows(json.loads(invoke(indexed)))
        assert rows[5::6] == [day[1:] for day in DAILY[:-1]] + [aggregate(CHART[-6:])]
    elif case == "own_daily":
        rows = output_rows(json.loads(invoke(indexed)))
        assert rows[5::6] == [day[1:] for day in DAILY]
    elif case == "session_hours":
        # Ten early closes make each text longer than any other symbol text.
        dates = (20161125, 20171124, 20181123, 20191129, 20201127,
                 20211126, 20221125, 20231124, 20241129, 20251128)
        hours = {key: day + "".join(f"#{date}/{early}#{date + 1}/{day}" for date in dates)
                 for key, day, early in (("regular_hours", "0930-1600", "0930-1300"),
                                         ("extended_hours", "0400-2000", "0400-1700"))}
        # The hours in a requested symbol's "session" can be as long.
        requested = {"session": hours["regular_hours"], **hours}
        index.write_text(json.dumps({"symbols": {"SYN:OTHER": {"syminfo": requested}}}))
        info = work / "syminfo.json"
        for given in (hours, {"_pineforge_runner_syminfo": {"strings": hours}}):
            info.write_text(json.dumps(given))
            runtime = json.loads(invoke(indexed + ["--syminfo", info]))["applied_runtime"]
            assert runtime["syminfo"] == hours, runtime
            assert runtime["symbol_feeds"]["symbols"]["SYN:OTHER"]["facts"] == requested, runtime
    elif case == "record_fields":
        # Some of these the engine works with, the others only a script reads.
        texts = {"type": "stock", "currency": "EUR", "ticker": "LANTERN", "basecurrency": "JPY",
                 "description": "Paper lanterns", "volumetype": "tick", "sector": "Paper"}
        numbers = {"pricescale": 100, "minmove": 5, "employees": 40}
        table = {"shareholders": 7}
        nothing = {"industry": "", "root": None, "delisted": True, "aliases": ["LAMP"]}
        flat = {**texts, **numbers, **nothing, "syminfo_metadata": table}
        block = {"_pineforge_runner_syminfo": {
                     "type": texts["type"],
                     "strings": {key: text for key, text in texts.items() if key != "type"}},
                 "syminfo_metadata": {**numbers, **table}}
        index.write_text(json.dumps({"symbols": {"SYN:OTHER": {"syminfo": flat}}}))
        info = work / "syminfo.json"
        for given, single, listed in ((flat, {**texts, **numbers}, table),
                                      (block, texts, {**numbers, **table})):
            info.write_text(json.dumps(given))
            expected = {**single, "syminfo_metadata": [[key, value] for key, value in listed.items()]}
            for host in ([runner], [sys.executable, "-B", DOCKER / "run_json.py"]):
                report = json.loads(invoke([*host, *indexed[1:], "--syminfo", info]))
                runtime = report["applied_runtime"]
                assert runtime["syminfo"] == expected, (host, runtime)
                assert runtime["symbol_feeds"]["symbols"]["SYN:OTHER"]["facts"] == {
                    **texts, **numbers, **table}, (host, runtime)
    elif case == "many_fields":
        # A record can have thousands of fields, such as a market's trading days one by one. To look for each name
        # among all others takes a hundred times as long for ten times as many. A build that checks each access to
        # memory needs far longer than others for both, so one run says how long the other one may take.
        def seconds():
            of = resource.getrusage(resource.RUSAGE_CHILDREN)
            return of.ru_utime + of.ru_stime

        def took(count, most):
            given = {"type": "stock", **{f"note:{number}": number for number in range(count)}, "sector": "Paper"}
            info = work / "syminfo.json"
            info.write_text(json.dumps(given))
            before = seconds()
            runtime = json.loads(invoke([*command, "--syminfo", info], limit=lambda: resource.setrlimit(
                resource.RLIMIT_CPU, (most, most))))["applied_runtime"]
            assert runtime["syminfo"] == given, f"{len(runtime['syminfo'])} of {count} fields, or another value"
            return seconds() - before

        took(100_000, max(20, int(30 * took(10_000, 60)) + 1))
    elif case == "ignored_names":
        # syminfo_metadata takes numbers, and for another symbol texts, too. Both programs name what sets nothing there.
        own = {"mintick": 0.25, "pointvalue": 20, "session_holidays": [20250113], "type": "stock"}
        told = {"qty_step": 0.5, **own, "shareholders": 7, "sector": "Paper", "delisted": True, "root": None,
                "industry": ""}
        info = work / "syminfo.json"
        for record, other, names, others in (
                ({"syminfo_metadata": told}, {"syminfo_metadata": told},
                 ["qty_step", *own, "sector"], [*own, "delisted"]),
                ({"qty_step": 0.5, **own, "syminfo_metadata": {"qty_step": 0.25, **own, "shareholders": 7}},
                 {**own, "syminfo_metadata": {**own, "shareholders": 7}}, [], [])):
            info.write_text(json.dumps(record))
            index.write_text(json.dumps({"symbols": {"SYN:OTHER": {"syminfo": other}}}))
            lines = [f"warning: inside syminfo_metadata{of} these names set nothing: {', '.join(ignored)}. "
                     "Write them beside it, in the symbol's record."
                     for of, ignored in (("", names), (" of SYN:OTHER", others)) if ignored]
            for host in ([runner], [sys.executable, "-B", DOCKER / "run_json.py"]):
                result = subprocess.run([*host, *indexed[1:], "--syminfo", info], capture_output=True)
                assert result.returncode == 0, (host, result)
                said = [line for line in result.stderr.decode().splitlines() if "syminfo_metadata" in line]
                assert said == lines, (host, said)
                named = json.loads(result.stdout)["diagnostics"].get("syminfo_metadata_ignored", [])
                assert named == names + [f"SYN:OTHER {name}" for name in others], (host, named)
        # The chart's form of a list of trading days counts for no other symbol. Both programs say so and keep it
        # back: thousands of names that set nothing would hold the strategy up. A list in the right form counts.
        opens = [1736173800000, 1736260200000]
        days = {"symbol_calendar_days": len(opens)}
        for day, at in enumerate(opens):
            days.update({f"symbol_calendar_open:{day}": at, f"symbol_calendar_close:{day}": at + 23_400_000})
        right = {"session_calendar": "\n".join(f"{at},{at + 23_400_000}" for at in opens)}
        # expectation corrected: "the days off" -> all of them, also those ahead of its data, because beside a named one
        # every other weekday counts as a trading day, and its first week and month begin with them.
        line = ("warning: the record of SYN:OTHER lists its trading days one by one (symbol_calendar_days). That form "
                "counts for the chart's symbol alone, so the run goes on without this list. Name all days off in "
                "session_holidays, also those of the same year ahead of its first bar, such as 1 January, or all "
                "trading days in session_calendar, one open_ms,close_ms pair per line.")
        for other, facts, told in ((days, {}, True), ({"syminfo_metadata": days}, {}, True),
                                   ({**days, **right}, right, False)):
            index.write_text(json.dumps({"symbols": {"SYN:OTHER": {"syminfo": {"type": "stock", **other}}}}))
            for host in ([runner], [sys.executable, "-B", DOCKER / "run_json.py"]):
                result = subprocess.run([*host, *indexed[1:]], capture_output=True)
                assert result.returncode == 0, (host, result)
                said = [each for each in result.stderr.decode().splitlines() if "symbol_calendar_days" in each]
                assert said == ([line] if told else []), (host, said)
                report = json.loads(result.stdout)
                named = report["diagnostics"].get("syminfo_metadata_ignored", [])
                assert named == (["SYN:OTHER symbol_calendar_days"] if told else []), (host, named)
                record = report["applied_runtime"]["symbol_feeds"]["symbols"]["SYN:OTHER"]["facts"]
                assert record == {"type": "stock", **facts}, (host, record)
    elif case == "ticker_from_id":
        # A record without a ticker names it in its tickerid.
        settings = '={"session":"extended","symbol":"SYN:LANTERN"}'
        info = work / "syminfo.json"
        for given, ticker in (({"tickerid": "SYN:LANTERN"}, "LANTERN"),
                              ({"tickerid": settings, "ticker": None}, "LANTERN"),
                              ({"tickerid": "LANTERN", "ticker": ""}, "LANTERN"),
                              ({"tickerid": "SYN:LANTERN", "ticker": "LAMP"}, "LAMP")):
            info.write_text(json.dumps(given))
            for host in ([runner], [sys.executable, "-B", DOCKER / "run_json.py"]):
                runtime = json.loads(invoke([*host, *command[1:], "--syminfo", info]))["applied_runtime"]
                assert runtime["syminfo"] == {**given, "ticker": ticker}, (host, runtime)
    elif case == "refused_fact":
        # The kind of a session is no hours. Both programs pass on what the engine says.
        index.write_text(json.dumps({"symbols": {"SYN:OTHER": {"syminfo": {"session": "regular"}}}}))
        for host in ([runner], [sys.executable, "-B", DOCKER / "run_json.py"]):
            failure = json.loads(invoke([*host, *indexed[1:]], 1))
            assert failure == {
                "engine": "pineforge",
                "error": "--symbol-feeds: the engine refused the session of SYN:OTHER: "
                         "strategy_set_symbol_facts: invalid session 'regular': write hours such as "
                         "0930-1600 or 24x7, and the kind in session_kind",
                "code": "symbol_metadata_rejected", "args": {"field": "session"}}, (host, failure)
    else:
        raise ValueError(case)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(sys.argv[1], *map(Path, sys.argv[2:]), Path(directory))
