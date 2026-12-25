"""The memory of the whole program: the plan before a run, the limit during it, the record after it.

The strategy library is a stand-in, so the engine's own numbers are given by the test,
and the process's limits are only recorded. tests/test_run_json_process_memory.py runs
real strategies under the system's own limit and reads the kernel's peak.
"""
import argparse
import contextlib
import ctypes
import errno
import fcntl
import io
import json
import mmap
import os
from pathlib import Path
import re
import resource
import sys
import tempfile
import threading
import types

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))

import pineforge_report_supervise as supervise
import run_json
import run_json_codes_test as codes
import test_run_json_bin as bars
import test_run_json_jailed_profile as jailed
import test_run_json_nonfinite_report as reports
import test_run_json_sink as sinks

MIB = 1024 * 1024
LIMIT_ENV = "PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES"
RECORD_ENV = "PINEFORGE_MEMORY_RECORD"
WORK_ENV = "PINEFORGE_WORK_FILE_LIMIT_BYTES"
CONTAINER = "--container-memory-limit"
CONTAINER_ENV = "PINEFORGE_CONTAINER_MEMORY_LIMIT_BYTES"
TRADES = "--closed-trades"
TRADES_ENV = "PINEFORGE_CLOSED_TRADES"
PLACE_ENV = "PINEFORGE_WORK_FILES"
SHARES =["container_memory_limit", "work_file_limit", "process_memory_limit"]  # its keys in a plan
NO_LIMIT = resource.RLIM_INFINITY
UNLIMITED = 2 ** 64 - 1  # the same as a library gets it
# The program's own, also where a test puts another one in its place.
COPIED_BARS, HAS_PROCESS = run_json._copied_bars, run_json._has_process
FILES, READ_ONLY, STACK = 20 * MIB, 18 * MIB, 8 * MIB  # of the stand-in program
START = run_json._PROGRAM_START_BYTES  # one fixed size for what it holds beside them
# expectation corrected: whole steps of 8 MiB -> files, stack and one fixed size, because the same
# command has to name the same number at every start.
PROGRAM = FILES + STACK + START
FREE = run_json._FREE_BYTES  # the number is the minimum and this
SCRIPT = run_json._SCRIPT_BYTES  # the part of it that stays free for the script
# expectation corrected: 437,888 -> 437,664, because the numbers of requests need no store any more.
SMALLEST = 437_664  # the number docs/pages/memory-management.md gives for the stores
CHART = 5  # rows of the chart that sinks.invoke and jailed.invoke write
ENGINE = {"store_minimum_bytes": SMALLEST, "store_bytes": 50_000_000, "fixed_bytes": 1_000_000,
          "feed_bytes": 0, "request_bytes": 20_000, "position_bytes": 3_000, "order_bytes": 400,
          "script_bytes": 5, "list_bytes": 600_000, "open_places": 0}
STORES = min(ENGINE["store_bytes"], SMALLEST + FREE - SCRIPT)  # what the number gives them
# expectation corrected: 1,623,405 -> 256 KiB more, because every plan counts the engine's windows on
# an auxiliary feed, so that one line holds with and without such a feed.
ENGINE_PART = 1_623_405 + 256 * 1024
PARTS = ["program", "bars", "reading", "engine", "arena", "report", "outputs", "spare"]
KEYS = ["program_name", *PARTS, "stores", "minimum_bytes", "total_bytes", "files_bytes",
        "files_bytes_without_trades", "files_bytes_per_trade", "closed_trades", "trade_rows_returned",
        "container_bytes", "container_bytes_without_trades", "container_bytes_per_trade",
        "container_refused_below_bytes", "container_disk_bytes", "open", "formula"]
FORMULA = ["version", "fixed_bytes", "container_fixed_bytes", "bar_file_bytes",
           "work_file_fixed_bytes", "chart_bar_work_bytes", "chart_bar_report_bytes",
           "closed_trade_work_bytes", "closed_trade_report_bytes",
           "feed_bar_room_bytes", "aux_bar_room_bytes", "live_work_bytes", "live_report_bytes",
           "chart_bar_bytes", "closed_trade_bytes", "feed_bar_bytes", "own_feed_bar_bytes",
           "aux_bar_bytes", "symbol_bytes", "feed_bytes", "spare_divisor"]
AREA = 128 * MIB  # the least size of the closed profile's scratch area
WINDOWS = 6 * MIB + 64 * 1024  # the fixed pieces of the report files
# Two writers of the engine and a path, the sum of src/memory_plan.cpp for a report file.
WRITER = 2 * (1024 + 2 * 64) * 1024 + 64 * 1024 + 1
# expectation corrected: the equity curve's 48 bytes a bar are gone, because a run under a number has
# limited stores, which keep the curve. The writers are new, because the engine counts them only
# when they are attached, and here that is after its answer.
REPORT = WINDOWS + 3 * MIB + WRITER  # with one 1 MiB piece on its way out, three times


class EnginePlan:
    """strategy_memory_plan_v1 with the given answers; one can depend on the question."""

    def __init__(self, answers):
        self.answers = {**ENGINE, **answers}
        self.questions = []

    def __call__(self, state, question, plan):
        asked, answer = question._obj, plan._obj
        assert (asked.struct_size, asked.version, answer.struct_size, answer.version) == (
            72, 1, 128, 1)
        self.questions.append((asked.chart_bars, asked.input_tf, asked.script_tf,
                               asked.bar_magnifier, asked.magnifier_samples))
        for name, value in self.answers.items():
            setattr(answer, name, value(asked) if callable(value) else value)
        return 0


def planned(library, **answers):
    library.strategy_memory_plan_v1 = EnginePlan(answers)
    return library


def with_stores(library):
    """Record every total that the stores are given."""
    library.stores = []

    def set_policy(state, policy):
        entry = policy._obj.entries[0]
        assert (policy._obj.entry_count, entry.kind) == (1, 32)
        library.stores.append(entry.capacity_bytes)
        return 0

    library.strategy_set_cache_policy_v1 = set_policy
    return library


class HostLimits:
    """The process's limits as the host has set them; every change is recorded."""

    def __init__(self):
        self.now = {resource.RLIMIT_DATA: (NO_LIMIT, NO_LIMIT),
                    resource.RLIMIT_STACK: (STACK, NO_LIMIT)}
        self.changes = []

    def getrlimit(self, name):
        return self.now[name]

    def setrlimit(self, name, values):
        self.now[name] = values
        self.changes.append((name, values))


def private(limit):
    """What the system lets a run allocate under a limit. The program's files, the stack and the
    shared windows of the report files are not private memory."""
    return limit - READ_ONLY - STACK - WINDOWS


@pytest.fixture(autouse=True)
def host(monkeypatch):
    """A program of 30 MiB private memory beside its files, which has used 40 MiB so far. The
    machine's own container is left out."""
    for name in (jailed.PROFILE_ENV, "PINEFORGE_MEMORY_LIMIT_BYTES", LIMIT_ENV, RECORD_ENV,
                 WORK_ENV, CONTAINER_ENV, TRADES_ENV, "PF_SCRATCH_ARENA_BYTES"):
        monkeypatch.delenv(name, raising=False)
    monkeypatch.setattr(run_json, "_CONTAINER_GROUP", "/no group")
    limits = HostLimits()
    monkeypatch.setattr(resource, "getrlimit", limits.getrlimit)
    monkeypatch.setattr(resource, "setrlimit", limits.setrlimit)
    monkeypatch.setattr(run_json, "_program_bytes", lambda: (30 * MIB, FILES, READ_ONLY, 40 * MIB))
    return limits


def whole(size):
    """Up to whole MiB."""
    return -(-size // MIB) * MIB


def plan_of(tmp_path, monkeypatch, *extra, library=None):
    library = with_stores(planned(sinks.SinkLibrary())) if library is None else library
    status, text, stderr, library = sinks.invoke(
        tmp_path, monkeypatch, library=library, extra=("--memory-plan", *extra))
    assert (status, stderr) == (0, ""), text
    assert text.endswith("\n") and text.count("\n") == 1
    return json.loads(text), library


def run_of(tmp_path, monkeypatch, *extra, library=None):
    library = with_stores(planned(sinks.SinkLibrary())) if library is None else library
    return sinks.invoke(tmp_path, monkeypatch, library=library, extra=extra)


def refusal(status, text, expected_status, code, args):
    failure = json.loads(text)
    assert status == expected_status, failure
    assert (failure["code"], failure["args"]) == (code, args), failure
    assert codes.catalogued(code, args)
    return failure["error"]


# --- the plan ------------------------------------------------------------------

def test_the_plan_names_every_part_and_runs_nothing(tmp_path, monkeypatch):
    plan, library = plan_of(tmp_path, monkeypatch)
    assert list(plan) == KEYS and list(plan["formula"]) == FORMULA
    assert plan["program_name"] == "run_json.py"
    # expectation corrected: the loader's estimate for this file -> 1 MiB, because every loader reads
    # its file in pieces now and needs no more than that.
    assert (plan["program"], plan["bars"], plan["reading"]) == (PROGRAM, CHART * 48, MIB)
    assert (plan["engine"], plan["report"]) == (ENGINE_PART, REPORT)
    assert (plan["arena"], plan["outputs"], plan["open"]) == (0, 0, {})
    # expectation corrected: a fiftieth of the sum -> one of the fixed and one of the counted parts,
    # each rounded down, and what makes the fixed bytes of the formula whole MiB, because the plan
    # has to be the sum that the formula states.
    fixed = sum(plan[name] for name in PARTS[:-1]) - CHART * 48
    least = 2 * MIB + fixed // 50 + CHART * 48 // 50
    assert least <= plan["spare"] < least + MIB
    assert plan["formula"]["fixed_bytes"] % MIB == 0
    # expectation corrected: the stores' default sizes -> what the number has above its minimum
    # without the 16 MiB that stay free for the script, and never more than the default sizes.
    assert plan["minimum_bytes"] == sum(plan[name] for name in PARTS) + SMALLEST
    assert plan["total_bytes"] == plan["minimum_bytes"] + FREE
    assert plan["stores"] == STORES
    assert library.rows == [] and library.installed == []
    # expectation corrected: 2 -> 1, because one strategy answers for any number of bars.
    assert library.calls.count("strategy_create") == library.calls.count("strategy_free") == 1


@pytest.mark.parametrize("own", [8 * MIB, 16 * MIB, 32 * MIB, 64 * MIB, 50_000_000])
def test_the_number_gives_the_stores_all_of_their_own_limit(tmp_path, monkeypatch, own):
    # The rule: everything but the stores, their own limit and 16 MiB that stay free for the script.
    plan, _ = plan_of(tmp_path, monkeypatch, "--memory-limit", str(own))
    others = sum(plan[name] for name in PARTS)
    assert (plan["stores"], plan["total_bytes"]) == (own, others + own + SCRIPT)
    # expectation corrected: the minimum without this limit -> up to 1 MiB beside it, because the
    # fixed bytes of the formula are whole MiB with this limit among them.
    assert plan["minimum_bytes"] == others + SMALLEST
    assert plan["formula"]["fixed_bytes"] % MIB == 0
    status, text, _, library = run_of(
        tmp_path, monkeypatch, "--memory-limit", str(own), "--process-memory-limit", "auto")
    assert status == 0, text
    assert library.stores[-1] == own


@pytest.mark.parametrize("held,highest", [(START, 0), (0, FILES + STACK + START)],
                         ids=["now", "so far"])
def test_every_start_counts_the_same_until_it_holds_more(tmp_path, monkeypatch, held, highest):
    def start_with(more):
        monkeypatch.setattr(run_json, "_program_bytes", lambda: (
            held and held + more, FILES, READ_ONLY, highest and highest + more))

    usual = plan_of(tmp_path, monkeypatch)[0]
    start_with(0)
    assert plan_of(tmp_path, monkeypatch)[0] == usual
    # expectation corrected: refused -> counted with all that it holds. docs/pages/memory-management.md:
    # "Only a limit without room for the program, its bars and 12 MiB to work in is refused".
    start_with(MIB)
    more = plan_of(tmp_path, monkeypatch)[0]
    assert more["program"] == usual["program"] + MIB and more["total_bytes"] > usual["total_bytes"]


def test_the_engine_is_asked_once_and_the_target_never_moves_the_number(tmp_path, monkeypatch):
    def plan(*frames):
        # For few bars this engine counts the smaller of two products; the larger one is for all.
        library = planned(sinks.SinkLibrary(), position_bytes=lambda asked: min(
            100 * asked.chart_bars, 4_000))
        answer, _ = plan_of(tmp_path, monkeypatch, "--bar-magnifier", "true",
                            "--magnifier-samples", "7", *frames, library=library)
        # expectation corrected: two questions about 5 bars from "1" to "5" -> one about very many
        # bars without timeframes, because no bar and no target may change the number later on.
        assert library.strategy_memory_plan_v1.questions == [(1 << 30, None, None, 1, 7)]
        return answer

    finest = plan("--input-tf", "1", "--script-tf", "1")
    assert finest["engine"] == ENGINE_PART - 3_000 + 4_000
    assert finest["formula"]["chart_bar_bytes"] == 48
    for frames in ([], ["--script-tf", "5"], ["--script-tf", "60"], ["--script-tf", "1D"]):
        assert plan("--input-tf", "1", *frames) == finest


def test_a_magnifier_that_is_not_given_follows_the_script_in_the_plan_too(tmp_path, monkeypatch):
    library = planned(sinks.SinkLibrary())
    library.strategy_declares_bar_magnifier = lambda: 1
    plan_of(tmp_path, monkeypatch, "--magnifier-samples", "7", library=library)
    assert library.strategy_memory_plan_v1.questions == [(1 << 30, None, None, 1, 7)]


def test_recorded_outputs_have_their_parts(tmp_path, monkeypatch):
    library = planned(sinks.SinkLibrary(outputs=True))
    library.strategy_outputs_series_count = lambda state: 2
    plan, _ = plan_of(tmp_path, monkeypatch, "--outputs", library=library)
    manifest = sinks.outputs_reader().manifest()
    assert plan["outputs"] == 12 * len(manifest) + (3 + 2) * 128 * 1024 + MIB
    assert plan["report"] == REPORT + 2 * 64 * 1024
    # A value is a text of 24 bytes in three work files at one time, the engine's sink, the list of
    # its series and the finished report, and once more in the report that goes out.
    # expectation corrected: 1,856 and 704 -> 192 and 64, because the 1,664 and 640 bytes of a closed
    # trade stand apart. docs/pages/memory-management.md: "A closed trade is a count of its own."
    formula = plan["formula"]
    assert (formula["chart_bar_work_bytes"], formula["chart_bar_report_bytes"]) == (
        192 + 2 * 3 * 24, 64 + 2 * 24)


def closed_plan(tmp_path, monkeypatch, area=None):
    """A plan of the closed profile, whose engine would refuse to work without an area."""
    if area is not None:
        monkeypatch.setenv("PF_SCRATCH_ARENA_BYTES", str(area))
    library = planned(jailed.ProfileLibrary())
    library.arena_status = 1
    status, text, stderr = jailed.invoke(
        tmp_path, monkeypatch, library, "--profile", "jailed", "--memory-plan")
    assert (status, stderr) == (0, ""), text
    return json.loads(text), library


def test_the_closed_profile_counts_its_area_whole(tmp_path, monkeypatch):
    plan, library = closed_plan(tmp_path, monkeypatch, AREA)
    end = KEYS.index("open")
    assert list(plan) == [*KEYS[:end], "scratch_area_bytes", *KEYS[end:]]
    # expectation corrected: 1 MiB and an open report text -> 4 MiB and nothing open, because
    # _prepare_report_json now says "Serialize once without keeping the text" and "The rows stay in
    # the run's arrays". One piece of 1 MiB counts three times, with its rows and short texts.
    assert (plan["arena"], plan["report"], plan["open"]) == (AREA, 4 * MIB, {})
    # The engine counts its tables. Two roots of 16 bytes for each bar come with the bar, so it is
    # asked with one page of roots only.
    assert (plan["engine"], plan["bars"]) == (ENGINE_PART, CHART * (48 + 2 * 16))
    assert [row[3] for row in library.history if row[0] == "scratch"] == [(*jailed.P0_FIXED, 256)]
    assert not any(row[0] == "run" for row in library.history)
    # expectation corrected: 2 -> 1, because one strategy answers for any number of bars.
    assert library.released == library.created and len(library.created) == 1


def test_a_plan_before_the_area_is_the_one_with_an_area_of_its_size(tmp_path, monkeypatch):
    plan, library = closed_plan(tmp_path, monkeypatch)
    assert library.arena_admissions == []
    assert plan["scratch_area_bytes"] == AREA
    assert closed_plan(tmp_path, monkeypatch, AREA)[0] == plan
    # An area of another size counts as it is; the plan still names the size that it asks for.
    smaller, _ = closed_plan(tmp_path, monkeypatch, AREA // 2)
    assert (smaller["arena"], smaller["scratch_area_bytes"]) == (AREA // 2, AREA)
    assert smaller["formula"] == plan["formula"]


def test_the_spare_of_a_large_area_holds_the_tables_about_it(tmp_path, monkeypatch):
    # For each MiB the engine keeps one bit, the four bytes of its old rows, and up to three entries
    # of four bytes in the lists of the files there: a list that doubles, and the one it leaves.
    usual, large = (closed_plan(tmp_path, monkeypatch, size)[0] for size in (AREA, 1 << 40))
    assert large["arena"] == 1 << 40
    assert large["spare"] - usual["spare"] >= 17 * ((1 << 40) - AREA) // MIB


# 4 MiB and 1,856 bytes for each bar, in whole MiB, and never less than 128 MiB.
@pytest.mark.parametrize("count,area", [(1_000, 134_217_728), (100_000, 190_840_832)])
def test_the_area_grows_with_the_bars_above_its_least_size(monkeypatch, count, area):
    library = planned(bars.Library())
    library.strategy_set_scratch_tables_v1 = lambda *args: 0
    status, plan, _, _ = bars.invoke(monkeypatch, "--chart-bars", count, "--profile", "jailed",
                                     "--memory-plan", library=library)
    assert status == 0, plan
    assert plan["scratch_area_bytes"] == plan["arena"] == area


def test_metrics_only_counts_no_writer_of_a_report_file(tmp_path, monkeypatch):
    plan, _ = plan_of(tmp_path, monkeypatch, "--metrics-only=auto")
    assert plan["report"] == REPORT - WRITER
    # expectation corrected: the key report -> nothing, because open names the engine's places only.
    # The trade rows of this mode lie in a mapped file of the run, which files_bytes counts.
    assert plan["open"] == {}


def test_every_open_place_of_the_engine_has_its_clause(tmp_path, monkeypatch):
    header = (ROOT / "src" / "memory_plan.hpp").read_text(encoding="utf-8")
    places = dict(re.findall(r"constexpr std::uint32_t (\w+) = 1u << (\d+);", header))
    # expectation corrected: eight places -> nine, because src/memory_plan.hpp now names the drawings
    # that a script has removed and its arena still keeps.
    assert places == {"covers": "0", "lot_exits": "1", "session_texts": "2", "text_search": "3",
                      "lots": "4", "labels": "6", "orders": "7", "lists": "8", "removed_drawings": "9"}
    plan, _ = plan_of(tmp_path, monkeypatch, library=planned(
        sinks.SinkLibrary(), open_places=(1 << 10) - 1))
    # expectation corrected: the bits as one number -> a clause for each, because a reader has to see
    # what was not counted in full. The engine has no bit 5, so that one shows its number.
    assert plan["open"] == {"engine": (
        "exit names, exits on open lots, session texts, text patterns, open lots, bit 5, "
        "ids or comments, waiting orders, objects of the script's own types, texts in lists, "
        "removed drawings")}
    # The two other programs have the same words, one for each bit.
    for program in ("batch_memory.cpp", "process_memory.cpp"):
        source = (ROOT / "runner" / program).read_text(encoding="utf-8")
        words = re.search(r'\{\s*("exit names".*?)\};', source, re.DOTALL)[1]
        assert re.findall(r'"([^"]*)"|nullptr', words) == [
            run_json._OPEN_PLACES.get(bit, "") for bit in range(10)], program


def selected_library(monkeypatch):
    class Library(reports.ReportLib):
        def __init__(self, *args, **kwargs):
            super().__init__(*args, **kwargs)
            with_stores(planned(self))

    monkeypatch.setattr(reports, "ReportLib", Library)


def test_a_selected_range_has_a_plan(tmp_path, monkeypatch):
    selected_library(monkeypatch)
    result = reports.Harness(tmp_path).run("selected", phase_fd=False, extra=["--memory-plan"])
    assert (result.status, result.stderr) == (0, ""), result.stdout
    plan = json.loads(result.stdout)
    assert list(plan) == KEYS and plan["bars"] == 10 * 48  # the whole file, not the fed rows
    assert "native.start" not in result.events


@pytest.mark.parametrize("mode,phase_fd,extra", [
    ("selected", False, ["--validate-window-only"]), ("ordinary", True, [])],
    ids=["validation", "phases"])
def test_a_plan_beside_an_option_for_a_run_is_refused(tmp_path, monkeypatch, mode, phase_fd, extra):
    selected_library(monkeypatch)
    result = reports.Harness(tmp_path).run(mode, phase_fd=phase_fd, extra=["--memory-plan", *extra])
    refusal(result.status, result.stdout, 2, "run_request_invalid", {"option": "arguments"})
    assert result.records == [] and result.library.calls == []


def test_a_library_without_a_plan_is_refused(tmp_path, monkeypatch):
    status, text, _, library = sinks.invoke(tmp_path, monkeypatch, extra=("--memory-plan",))
    refusal(status, text, 1, "strategy_library_incompatible", {"reason": "setter_missing"})
    assert library.rows == []


def test_a_plan_the_engine_cannot_give_keeps_the_engine_s_code(tmp_path, monkeypatch):
    library = jailed.ProfileLibrary()

    def refuse(state, question, plan):
        library.failure = ("out_of_memory", {})
        return 1

    library.strategy_memory_plan_v1 = refuse
    status, text, _ = jailed.invoke(tmp_path, monkeypatch, library, "--memory-plan")
    assert "scratch test failure" in refusal(status, text, 1, "out_of_memory", {})
    assert library.released == library.created


def test_a_missing_chart_keeps_the_loader_s_refusal(tmp_path, monkeypatch):
    status, failure, _, library = bars.invoke(
        monkeypatch, "--ohlcv", tmp_path / "missing.csv", "--memory-plan",
        library=planned(bars.Library()))
    assert status == 1 and library.rows == []
    assert (failure["code"], failure["args"]) == ("chart_bars_unreadable", {"reason": "io"})


def test_a_run_without_the_options_is_left_alone(tmp_path, monkeypatch):
    def forbidden(*args):
        raise AssertionError("the program was prepared for a memory plan")

    monkeypatch.setattr(run_json, "_load_late_parts", forbidden)
    library = planned(sinks.SinkLibrary())
    asked = sinks.invoke(tmp_path, monkeypatch, library=library)
    plain = sinks.invoke(tmp_path, monkeypatch)
    assert asked[0] == 0 and asked[:3] == plain[:3]
    assert library.strategy_memory_plan_v1.questions == []


# --- the plan from counts ----------------------------------------------------------

def bar_file(tmp_path, name, count, kind, *, feed=True):
    if kind == "csv":
        return bars.csv_file(tmp_path, name + ".csv", count=count)
    rows = [(100., 102., 99., 101., 3., bars.T0 + i * 60000) for i in range(count)]
    return bars.binary_file(tmp_path, feed=feed, values=rows, name=name + ".bin")[0]


@pytest.mark.parametrize("closed", [False, True], ids=["ordinary", "closed"])
@pytest.mark.parametrize("aux_bars", [4, 700], ids=["aux feed below the chart", "aux feed above it"])
@pytest.mark.parametrize("kind", ["csv", "binary"])
def test_counts_files_and_the_plain_sum_give_the_same_numbers(
        tmp_path, monkeypatch, kind, aux_bars, closed):
    def plan(*options):
        library = planned(bars.Library())
        library.strategy_set_native_security_feed = lambda *args: 0
        library.strategy_set_scratch_tables_v1 = lambda *args: 0
        status, document, stderr, _ = bars.invoke(
            monkeypatch, *options, "--profile", "jailed" if closed else "unjailed", "--memory-plan",
            library=library)
        assert (status, stderr, library.rows) == (0, "", []), document
        return document

    def index(name, minute, hour, own):
        (tmp_path / name).write_text(json.dumps({
            "symbols": {"X:A": {"feeds": {"1": minute, "60": hour}}, "X:B": {"feeds": {"60": hour}}},
            "own_feeds": {"1": own}}))
        return tmp_path / name

    chart = bar_file(tmp_path, "chart", 600, kind, feed=False)
    minute, hour, own = (bar_file(tmp_path, name, count, kind)
                         for name, count in (("minute", 400), ("hour", 300), ("own", 200)))
    aux = bar_file(tmp_path, "aux", aux_bars, "csv")  # the program takes no other kind
    from_files = plan(
        "--ohlcv" if kind == "csv" else "--ohlcv-bin", chart,
        "--symbol-feeds", index("files.json", minute.name, hour.name, own.name),
        "--aux-security-feed", aux, "--aux-security-input-tf", "1")
    from_counts = plan("--chart-bars", 600, "--symbol-feeds", index("counts.json", 400, 300, 200),
                       "--aux-bars", aux_bars)

    # The sums that anybody can do with the plan of the strategy alone. The engine copies the chart
    # beside an auxiliary feed, so that feed counts at least as many bars.
    small, aux_counted = plan()["formula"], max(600, aux_bars)
    counted = (small["chart_bar_bytes"] * 600 + small["feed_bar_bytes"] * (400 + 300 + 300)
               + small["own_feed_bar_bytes"] * 200 + small["aux_bar_bytes"] * aux_counted
               + small["symbol_bytes"] * 2 + small["feed_bytes"] * 4)
    room = (small["chart_bar_work_bytes"] * 600 + small["closed_trade_work_bytes"] * 600
            + small["feed_bar_room_bytes"] * (400 + 300 + 300 + 200)
            + small["aux_bar_room_bytes"] * aux_counted)
    if closed:  # the work files lie in the scratch area, which is memory, and no file is written
        area = max(small["scratch_area_least_bytes"], whole(small["work_file_fixed_bytes"] + room))
        counted, room = counted + area, 0
    else:
        room += (small["chart_bar_report_bytes"] + small["closed_trade_report_bytes"]) * 600
    counted += counted // small["spare_divisor"]
    for answer, files in (
            (from_files, sum(file.stat().st_size for file in (chart, minute, hour, hour, own, aux))),
            (from_counts, small["bar_file_bytes"] * (600 + 400 + 300 + 300 + 200 + aux_counted))):
        assert answer["total_bytes"] == small["fixed_bytes"] + counted
        assert answer["files_bytes"] == files + room
        assert answer["container_bytes"] == whole(
            small["container_fixed_bytes"] + counted + files + room)
        assert answer["container_disk_bytes"] == (
            answer["container_bytes"] if closed else whole(small["container_fixed_bytes"] + counted))
        assert answer["formula"] == small
        assert (answer["closed_trades"], answer["trade_rows_returned"]) == (600, False)
        assert not closed or answer["scratch_area_bytes"] == area
    # 8 MiB beside the program and 4 MiB for small files.
    assert small["container_fixed_bytes"] == small["fixed_bytes"] + 12 * MIB
    least = ["scratch_area_least_bytes"] if closed else []
    assert list(small) == [*FORMULA[:5], *least, *FORMULA[5:]]
    # expectation corrected: 1,856 and 704 for a bar -> 192 and 64 for a bar, 1,664 and 640 for a closed
    # trade, because a trade is a count of its own (docs/pages/memory-management.md, the formula).
    bar, trade, held = ((192, 0), (1_664, 0), 48 + 32) if closed else ((192, 64), (1_664, 640), 48)
    assert [small[name] for name in FORMULA[3:15]] == [
        48, 4 * MIB, *bar, *trade, 8, 16, 0, 0, held, 0]


@pytest.mark.parametrize("closed", [False, True], ids=["ordinary", "closed"])
def test_orders_lots_and_names_of_trades_count_in_the_files(monkeypatch, closed):
    """The engine names what waiting orders, open lots and their exits hold in work files."""
    count = 1_000

    def plan(**answers):
        library = planned(bars.Library(), **answers)
        library.strategy_set_scratch_tables_v1 = lambda *args: 0
        status, document, stderr, _ = bars.invoke(
            monkeypatch, "--chart-bars", count, "--profile", "jailed" if closed else "unjailed",
            "--memory-plan", library=library)
        assert (status, stderr) == (0, ""), document
        return document

    usual = plan()
    assert plan(live_file_bytes=500_000, open_lots=10) == usual  # a few have room in the small files
    # So much that the closed profile's area has to be larger than its least size.
    many = plan(live_file_bytes=200_000_000, open_lots=10_000, trade_name_bytes=300)
    # A lot that is open when the run ends has a row like a closed trade. The closed profile never
    # holds the text of its report.
    work = 200_000_000 + 10_000 * (1_664 + 300) - MIB
    report = 0 if closed else 10_000 * 640
    # expectation corrected: the names in the bar's bytes -> in the closed trade's, which stand apart.
    assert many["formula"] == {**usual["formula"], "closed_trade_work_bytes": 1_664 + 300,
                               "live_work_bytes": work, "live_report_bytes": report}
    if closed:
        assert many["scratch_area_bytes"] == many["arena"] == whole(
            4 * MIB + (1_856 + 300) * count + work)
    else:
        assert many["files_bytes"] == usual["files_bytes"] + 300 * count + work + report
        counted = 48 * count
        assert many["container_bytes"] == whole(
            many["formula"]["container_fixed_bytes"] + counted + counted // 50 + many["files_bytes"])


@pytest.mark.parametrize("closed", [False, True], ids=["ordinary", "closed"])
def test_closed_trades_have_room_for_each_bar_or_for_the_number_that_is_said(monkeypatch, closed):
    count, area = 1_000, 0 if closed else None
    usual, none = (counted_plan(monkeypatch, count, *said, area=area) for said in ((), (TRADES, 0)))
    assert usual["closed_trades"] == count
    for trades in (0, 10, 100_000):
        plan = counted_plan(monkeypatch, count, TRADES, trades, area=area)
        assert plan["closed_trades"] == trades and plan["formula"] == usual["formula"]
        if closed:
            assert plan["scratch_area_bytes"] == max(
                AREA, whole(4 * MIB + 192 * count + 1_664 * trades))
        else:
            assert plan["files_bytes"] == usual["files_bytes"] + (1_664 + 640) * (trades - count)
        # Each plan also says what a plan for no closed trade says, and what each trade adds to that.
        assert [plan["files_bytes_without_trades"], plan["container_bytes_without_trades"]] == [
            none["files_bytes"], none["container_bytes"]]
        assert plan["files_bytes"] == none["files_bytes"] + trades * plan["files_bytes_per_trade"]
        # A container has whole MiB. Below the least size of its area a closed run gets its trades
        # for less.
        room = whole(none["container_bytes"] + trades * plan["container_bytes_per_trade"])
        above = room - plan["container_bytes"]
        assert above in (0, MIB) or closed and above > 0
    monkeypatch.setenv(TRADES_ENV, "7")
    assert counted_plan(monkeypatch, count, area=area)["closed_trades"] == 7
    assert counted_plan(monkeypatch, count, TRADES, 10, area=area)["closed_trades"] == 10  # the flag wins


@pytest.mark.parametrize("options,returned", [((), True), (("--metrics-only=auto",), False)],
                         ids=["with a sink", "without one"])
def test_only_a_run_with_a_sink_gives_the_rows_of_its_trades_back(tmp_path, monkeypatch, options, returned):
    plan, _ = plan_of(tmp_path, monkeypatch, *options, library=planned(
        sinks.SinkLibrary(), open_lots=1_000, trade_name_bytes=100, trade_returned_bytes=250))
    formula = plan["formula"]
    assert plan["trade_rows_returned"] is returned
    assert (formula["closed_trade_work_bytes"], formula["closed_trade_report_bytes"]) == (
        1_664 + 100 - (250 if returned else 0), 640)
    # The rows of the last fill are still there when it has closed every open lot.
    assert formula["live_work_bytes"] == 1_000 * (1_664 + 100) - MIB


def test_binary_files_and_their_counts_have_one_plan(tmp_path, monkeypatch):
    chart = bar_file(tmp_path, "chart", 600, "binary", feed=False)
    other = bar_file(tmp_path, "other", 400, "binary")
    plans = [bars.invoke(
        monkeypatch, *options, "--symbol-feeds", bars.index_file(tmp_path, feeds={"1": feed}),
        "--memory-plan", library=planned(bars.Library()))[:2]
        for options, feed in ((["--ohlcv-bin", chart], other.name), (["--chart-bars", 600], 400))]
    assert plans[0] == plans[1] and plans[0][0] == 0


@pytest.mark.parametrize("kind", ["csv", "binary"])
def test_a_chart_without_rows_counts_like_no_chart(tmp_path, monkeypatch, kind):
    # expectation corrected: chart_bars_unreadable -> a plan of 0 bars, because zero is a count like
    # any other: the line of the formula holds from no bar on. A run still refuses such a chart.
    chart = bar_file(tmp_path, "chart", 0, kind, feed=False)
    none, empty = (
        bars.invoke(monkeypatch, *options, "--memory-plan", library=planned(bars.Library()))[:2]
        for options in ((), ("--ohlcv" if kind == "csv" else "--ohlcv-bin", chart)))
    assert none[0] == 0 and none[1]["bars"] == none[1]["files_bytes"] == 0
    # A header is a file of some bytes, for which a container needs one more MiB.
    header = chart.stat().st_size
    more = {"files_bytes": header, "files_bytes_without_trades": header, **{
        name: whole(header) for name in ("container_bytes", "container_bytes_without_trades",
                                         "container_refused_below_bytes")}}
    assert empty == (0, {**none[1], **{name: none[1][name] + size for name, size in more.items()}})


ARGUMENTS = "run_request_invalid", {"option": "arguments"}


@pytest.mark.parametrize("options,exit_status,code,args", [
    (["--chart-bars", "5"], 2, *ARGUMENTS),
    (["--ohlcv", "chart.csv", "--aux-bars", "5"], 2, *ARGUMENTS),
    (["--ohlcv", "chart.csv", "--symbol-feeds", "counts.json"], 1,
     "symbol_feeds_refused", {"reason": "feed_path_invalid"}),
    (["--memory-plan", "--ohlcv", "chart.csv", "--chart-bars", "5"], 2, *ARGUMENTS),
    (["--memory-plan", "--aux-security-feed", "chart.csv", "--aux-security-input-tf", "1",
      "--aux-bars", "5"], 2, *ARGUMENTS)],
    ids=["chart of a run", "aux feed of a run", "index of a run", "beside a chart", "beside an aux feed"])
def test_a_count_in_the_wrong_place_is_refused(tmp_path, monkeypatch, options, exit_status, code, args):
    monkeypatch.chdir(tmp_path)
    bars.csv_file(tmp_path)
    Path("counts.json").write_text(json.dumps({"symbols": {"X:A": {"feeds": {"1": 5}}}}))
    status, failure, _, library = bars.invoke(monkeypatch, *options, library=planned(bars.Library()))
    assert (status, failure["code"], failure["args"]) == (exit_status, code, args)
    assert library.rows == []


@pytest.mark.parametrize("before", [0, 1_000], ids=["behind the header", "far inside a piece of the file"])
@pytest.mark.parametrize("length,more", [(65_536, 0), (65_537, 8), (200_000, 8 * 134_464)])
@pytest.mark.parametrize("end", [b"\n", b"\r\n", b""], ids=["line feed", "both ends", "no end"])
def test_a_line_of_any_length_has_its_room(tmp_path, monkeypatch, before, length, more, end):
    # expectation corrected: a line of more than 64 KiB is refused -> each byte above that counts with
    # eight bytes, because docs/pages/memory-management.md now says that a line can have any length.
    chart = bars.csv_file(tmp_path, count=before)
    with chart.open("ab") as file:
        file.write(b"1" * length + end)
    status, plan, _, _ = bars.invoke(
        monkeypatch, "--ohlcv", chart, "--memory-plan", library=planned(bars.Library()))
    assert (status, plan["reading"], plan["bars"]) == (0, MIB + more, (before + 1) * 48)


def test_a_symbol_with_more_session_days_than_counted_is_refused(tmp_path, monkeypatch):
    def answer(days):
        index = tmp_path / "symbols.json"
        index.write_text(json.dumps({"symbols": {"X:A": {
            "syminfo": {"session_holidays": [20250101] * days}, "feeds": {}}}}))
        return bars.invoke(monkeypatch, "--symbol-feeds", index, "--memory-plan",
                           library=planned(bars.Library()))[:2]

    assert answer(1024)[0] == 0
    status, failure = answer(1025)
    assert (status, failure["code"], failure["args"]) == (1, *ARGUMENTS)
    assert "1024 facts and session days" in failure["error"]


# --- the limit -------------------------------------------------------------------

def test_the_minimum_is_enough_and_leaves_the_report_as_it_is(tmp_path, monkeypatch, host):
    plain = run_of(tmp_path, monkeypatch)
    minimum = plan_of(tmp_path, monkeypatch)[0]["minimum_bytes"]
    limited = run_of(tmp_path, monkeypatch, "--process-memory-limit", str(minimum))
    assert limited[0] == 0 and limited[:3] == plain[:3]
    assert limited[3].stores == [SMALLEST]
    assert host.changes == [(resource.RLIMIT_DATA, (private(minimum), NO_LIMIT)),
                            (resource.RLIMIT_DATA, (NO_LIMIT, NO_LIMIT))]


@pytest.mark.parametrize("why", ["a disk", "an older library", "nothing can go", "files are memory",
                                 "a limit for the files"])
def test_the_stores_have_a_least_room_where_memory_can_go_to_files(tmp_path, monkeypatch, why):
    """At the smallest limit 4 MiB above their smallest sizes, so that a run doesn't read and write every row
    by itself. Elsewhere a run that just fits could end for it. No other number of the plan changes."""
    usual = plan_of(tmp_path, monkeypatch)[0]
    limit = ["--process-memory-limit", str(usual["minimum_bytes"])]
    monkeypatch.setattr(run_json, "_files_in_memory", lambda folder: why == "files are memory")
    if why == "an older library":
        monkeypatch.delattr(Moving, "pf_heap_files_v1")
    elif why == "nothing can go":
        monkeypatch.setattr(Moving, "possible", False)
    elif why == "a limit for the files":
        limit += ["--work-file-limit", str(1 << 30)]
    stores = SMALLEST + 4 * MIB if why == "a disk" else SMALLEST
    plan, _ = plan_of(tmp_path, monkeypatch, *limit, library=with_stores(planned(MovingLibrary())))
    assert plan == {**usual, "process_memory_limit": usual["minimum_bytes"], "stores": stores}
    limited = run_of(tmp_path, monkeypatch, *limit, library=with_stores(planned(MovingLibrary())))
    assert limited[0] == 0 and limited[3].stores == [stores]


@pytest.mark.parametrize("by_flag", [True, False], ids=["flag", "environment"])
def test_auto_is_the_number_of_the_plan_and_of_the_record(tmp_path, monkeypatch, host, by_flag):
    plain = run_of(tmp_path, monkeypatch)
    number = plan_of(tmp_path, monkeypatch)[0]["total_bytes"]
    record = tmp_path / "record.json"
    if not by_flag:
        monkeypatch.setenv(LIMIT_ENV, "auto")
    extra = ("--process-memory-limit", "auto") if by_flag else ()
    limited = run_of(tmp_path, monkeypatch, "--memory-record", str(record), *extra)
    assert limited[0] == 0 and limited[:3] == plain[:3]
    line = json.loads(record.read_text())
    assert line["number_bytes"] == line["limit_bytes"] == number
    assert limited[3].stores == [STORES]
    assert host.changes[0] == (resource.RLIMIT_DATA, (private(number), NO_LIMIT))


@pytest.mark.parametrize("by_flag", [True, False], ids=["flag", "environment"])
def test_one_byte_less_is_refused_before_a_bar_is_read(tmp_path, monkeypatch, host, by_flag):
    minimum = plan_of(tmp_path, monkeypatch)[0]["minimum_bytes"]

    def forbidden(path):
        raise AssertionError("a bar was read")

    monkeypatch.setattr(run_json, "load_bars", forbidden)
    monkeypatch.setenv(LIMIT_ENV, str(1 << 40 if by_flag else minimum - 1))  # the flag wins
    extra = ("--process-memory-limit", str(minimum - 1)) if by_flag else ()
    status, text, _, library = run_of(tmp_path, monkeypatch, *extra)
    said = refusal(status, text, 1, "setting_rejected", {
        "input": "process_memory_limit", "reason": "value_below_minimum",
        "minimum_bytes": str(minimum)})
    for part in (str(minimum - 1), f"program {PROGRAM}", f"bars {CHART * 48}", f"stores {SMALLEST}",
                 "raise --process-memory-limit"):
        assert part in said
    assert library.stores == [] and host.changes == []


LARGE = {"order_bytes": 40 * MIB, "list_bytes": 30 * MIB}  # what a run could need at the worst


def test_no_run_is_refused_for_what_it_could_need_at_the_worst(tmp_path, monkeypatch, host):
    """The program, its bars and 12 MiB to work in are enough, with Python's own part of the report. What
    finds no room there goes to a file, and the stores have their smallest sizes."""
    def library():
        return with_stores(planned(sinks.SinkLibrary(), **LARGE))

    def limited(limit):
        return run_of(tmp_path, monkeypatch, "--process-memory-limit", str(limit), library=library())

    plan, plain = plan_of(tmp_path, monkeypatch, library=library())[0], run_of(tmp_path, monkeypatch)
    least = PROGRAM + CHART * 48 + MIB + REPORT + 12 * MIB
    assert plan["minimum_bytes"] == least < plan["total_bytes"] - FREE
    ended = limited(least)
    assert ended[0] == 0 and ended[:3] == plain[:3] and ended[3].stores == [SMALLEST]
    assert host.changes[0] == (resource.RLIMIT_DATA, (private(least), NO_LIMIT))
    said = refusal(*limited(least - 1)[:2], 1, "setting_rejected", {
        "input": "process_memory_limit", "reason": "value_below_minimum", "minimum_bytes": str(least)})
    assert said == (
        f"--process-memory-limit: {least - 1} bytes are too few, this run needs at least {least}: "
        f"program {PROGRAM}, bars {CHART * 48}, reading {MIB}, report {REPORT}, room to work {12 * MIB}; "
        "raise --process-memory-limit")


def test_a_total_below_the_smallest_one_counts_as_that_one(tmp_path, monkeypatch):
    small, least = (plan_of(tmp_path, monkeypatch, "--memory-limit", str(own))[0] for own in (1, SMALLEST))
    assert small == least and small["stores"] == SMALLEST


# expectation corrected: the stores get 10 MB of 10 MB -> 5 MB of 10 MB, because half of what lies
# above the minimum stays free for the script. The rule's own example: a limit 10 MB above the
# minimum gives the stores 5 MB of it. From 32 MiB on no more than 16 MiB stay free.
@pytest.mark.parametrize("room,own,stores", [
    (10_000_000, None, SMALLEST + 5_000_000), (40 * MIB, None, SMALLEST + 24 * MIB),
    (1 << 30, None, 50_000_000), (10_000_000, 1_000_000, 1_000_000),
    (10_000_000, 20_000_000, SMALLEST + 5_000_000)],
    ids=["half", "all but 16 MiB", "their default sizes", "own limit is smaller", "own limit is larger"])
def test_the_stores_get_their_share_of_what_a_limit_leaves(tmp_path, monkeypatch, room, own, stores):
    extra = () if own is None else ("--memory-limit", str(own))
    minimum = plan_of(tmp_path, monkeypatch, *extra)[0]["minimum_bytes"]
    status, text, _, library = run_of(
        tmp_path, monkeypatch, "--process-memory-limit", str(minimum + room), *extra)
    assert status == 0, text
    assert library.stores[-1] == stores


@pytest.mark.parametrize("room,stores", [(10_000_000, SMALLEST + 5_000_000), (-1, SMALLEST)],
                         ids=["enough", "too small"])
def test_a_plan_shows_what_a_limit_leaves_and_never_refuses(tmp_path, monkeypatch, host, room, stores):
    usual = plan_of(tmp_path, monkeypatch)[0]
    limit = usual["minimum_bytes"] + room
    plan, _ = plan_of(tmp_path, monkeypatch, "--process-memory-limit", str(limit))
    assert list(plan) == [*KEYS[:-2], "process_memory_limit", *KEYS[-2:]]
    # expectation corrected: total_bytes no longer follows the limit's stores, because it is the
    # number of this command, with and without a limit.
    assert plan == {**usual, "stores": stores, "process_memory_limit": limit}
    assert host.changes == []


def test_a_lower_limit_of_the_host_stays(tmp_path, monkeypatch, host):
    host.now = {resource.RLIMIT_DATA: (50 * MIB, 60 * MIB), resource.RLIMIT_STACK: (NO_LIMIT, NO_LIMIT)}
    status, text, _, _ = run_of(tmp_path, monkeypatch, "--process-memory-limit", str(1 << 40))
    assert status == 0, text
    assert host.changes == [(resource.RLIMIT_STACK, (STACK, NO_LIMIT)),
                            (resource.RLIMIT_STACK, (NO_LIMIT, NO_LIMIT))]


def test_the_closed_profile_s_area_is_not_private_memory(tmp_path, monkeypatch, host):
    monkeypatch.setenv("PF_SCRATCH_ARENA_BYTES", str(128 * MIB))
    library = with_stores(planned(jailed.ProfileLibrary()))
    status, text, stderr = jailed.invoke(
        tmp_path, monkeypatch, library, "--profile", "jailed", "--process-memory-limit", str(1 << 30))
    assert (status, stderr) == (0, ""), text
    assert host.changes[0] == (
        resource.RLIMIT_DATA, ((1 << 30) - READ_ONLY - STACK - 128 * MIB, NO_LIMIT))


def test_every_state_of_a_benchmark_gets_the_share(tmp_path, monkeypatch):
    status, text, _, library = run_of(tmp_path, monkeypatch, "--process-memory-limit", str(1 << 30),
                                      "--bench", "--warmup", "1", "--repeats", "2")
    assert status == 0, text
    assert len(library.stores) == 1 + 2 + 1 and len(set(library.stores)) == 1


@pytest.mark.parametrize("variable", [LIMIT_ENV, CONTAINER_ENV], ids=["program", "container"])
def test_a_selected_range_is_limited_and_a_validation_is_not(tmp_path, monkeypatch, host, variable):
    selected_library(monkeypatch)
    harness = reports.Harness(tmp_path)
    monkeypatch.setenv(variable, "1")
    refused = harness.run("selected", phase_fd=False)
    assert json.loads(refused.stdout)["code"] == "setting_rejected"
    checked = harness.run("selected", phase_fd=False, extra=["--validate-window-only"])
    assert checked.status == 0 and json.loads(checked.stdout)["validation_only"] is True
    assert "native.start" not in refused.events and host.changes == []


BYTES, CLOSED = "a whole number of bytes", "a nonnegative int64 number of closed trades"


@pytest.mark.parametrize("option,variable,wanted", [
    ("--process-memory-limit", LIMIT_ENV, BYTES), ("--work-file-limit", WORK_ENV, BYTES),
    (CONTAINER, CONTAINER_ENV, BYTES), (TRADES, TRADES_ENV, CLOSED)])
@pytest.mark.parametrize("by_flag", [True, False], ids=["flag", "environment"])
def test_a_limit_that_is_no_number_is_refused_by_name(
        tmp_path, monkeypatch, option, variable, wanted, by_flag):
    if not by_flag:
        monkeypatch.setenv(variable, "1.5")
    status, failure, _, library = bars.invoke(
        monkeypatch, "--ohlcv", bars.csv_file(tmp_path), *((option, "1.5") if by_flag else ()),
        library=planned(bars.Library()))
    assert (status, failure["code"], failure["args"]) == (2, *ARGUMENTS)
    assert f"argument {option}: expected {wanted}" in failure["error"]
    assert library.calls == []


# --- the room for files ------------------------------------------------------------

SMALL_FILES = 4 * MIB


# expectation corrected: the plan's number -> none with auto, because docs/pages/memory-management.md now
# says that this number ends no run.
@pytest.mark.parametrize("flag,variable,most", [
    ("auto", None, None), (None, "auto", None), ("7", "auto", 7), (None, "7", 7), (None, None, None)],
    ids=["auto", "auto in the variable", "the flag wins", "variable", "none"])
def test_the_library_is_loaded_with_the_work_files_limit_as_a_number(
        tmp_path, monkeypatch, flag, variable, most):
    chart = bars.csv_file(tmp_path, count=5)
    index = bars.index_file(tmp_path, feeds={"1": bars.csv_file(tmp_path, "other.csv", count=4).name})
    library, found = planned(bars.Library()), []

    def load(path):
        found.append(os.environ.get(WORK_ENV))
        return library

    monkeypatch.setattr(run_json, "load_strategy", load)
    if variable is not None:
        monkeypatch.setenv(WORK_ENV, variable)
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        status = run_json.main(["--so", "unused.so", "--ohlcv", str(chart), "--symbol-feeds", str(index),
                                *(("--work-file-limit", flag) if flag is not None else ())])
    assert (status, err.getvalue()) == (0, ""), out.getvalue()
    assert set(found) == {None if most is None else str(most)}
    assert os.environ.get(WORK_ENV) == variable  # after the run as the host had set it


@pytest.fixture
def large_files(monkeypatch):
    """The files of a run take a TiB, more than any plan has room for. Called with the text on the error
    output it gives the number of the plan and what stands behind it."""
    sizes = iter([{}])  # those that are open before the run
    monkeypatch.setattr(run_json._ProcessMemory, "open_files", lambda self: next(sizes, {(0, 0): 1 << 40}))

    def told(stderr):
        line = re.fullmatch(
            r"run_json: the files of this run take 1048576 MiB \(1099511627776 bytes\), and its plan had "
            r"room for \d+ MiB \((\d+) bytes\)\.(.*)\n", stderr)
        assert line, stderr
        return int(line[1]), line[2]

    return told


def test_a_plan_has_room_for_the_files_of_other_symbols(tmp_path, monkeypatch, large_files):
    chart = bars.csv_file(tmp_path, count=5)
    index = bars.index_file(tmp_path, feeds={"1": bars.csv_file(tmp_path, "other.csv", count=4).name})
    status, document, stderr, _ = bars.invoke(
        monkeypatch, "--ohlcv", chart, "--symbol-feeds", index, "--work-file-limit", "auto",
        library=planned(bars.Library()))
    assert status == 0, document
    # Also for the report, which is written when the engine's files are gone.
    assert large_files(stderr) == (SMALL_FILES + (1_856 + 704) * 5 + 8 * 4, "")


def test_a_plan_has_room_for_the_recorded_series_of_a_run(tmp_path, monkeypatch, large_files):
    library = planned(sinks.SinkLibrary(outputs=True))
    library.strategy_outputs_series_count = lambda state: 2
    status, text, stderr, _ = run_of(
        tmp_path, monkeypatch, "--outputs", "--work-file-limit", "auto", library=library)
    assert status == 0, text
    assert large_files(stderr) == (SMALL_FILES + (1_856 + 704 + 2 * (72 + 24)) * CHART, "")


def test_a_plan_has_room_for_the_orders_lots_and_names_of_a_run(tmp_path, monkeypatch, large_files):
    library = planned(
        sinks.SinkLibrary(), live_file_bytes=10 * MIB, open_lots=1_000, trade_name_bytes=100)
    status, text, stderr, _ = run_of(tmp_path, monkeypatch, "--work-file-limit", "auto", library=library)
    assert status == 0, text
    # One MiB of the small files is for them. Each open lot has a row like a closed trade.
    assert large_files(stderr) == (
        SMALL_FILES + (1_856 + 100 + 704) * CHART + 9 * MIB + 1_000 * (1_664 + 100 + 640), "")


@pytest.mark.parametrize("by_flag", [True, False], ids=["flag", "environment"])
def test_the_closed_profile_takes_no_limit_for_work_files(tmp_path, monkeypatch, by_flag):
    if not by_flag:
        monkeypatch.setenv(WORK_ENV, "auto")
    status, failure, _, library = bars.invoke(
        monkeypatch, "--ohlcv", bars.csv_file(tmp_path), "--profile", "jailed",
        *(("--work-file-limit", "auto") if by_flag else ()), library=planned(bars.Library()))
    assert (status, failure["code"], failure["args"]) == (2, *ARGUMENTS)
    assert "--work-file-limit is not for --profile jailed" in failure["error"]
    assert library.calls == []


@pytest.mark.parametrize("place", ["disk", "memory"])
def test_a_write_of_the_program_sums_all_files_of_the_run_and_no_others(tmp_path, monkeypatch, place):
    """The host's file is open before the library is loaded, and a memory file of another name holds
    rows of the stores. The engine's file is open twice. After the refusal no write goes through."""
    monkeypatch.setenv(PLACE_ENV, place)

    def unnamed(file=None):
        file = files.enter_context(file or tempfile.TemporaryFile(dir=tmp_path))
        file.write(b"x" * MIB)
        file.flush()
        return file.fileno()

    with contextlib.ExitStack() as files, run_json._ProcessMemory() as memory:
        unnamed()
        memory.limit_work_files(2 * MIB)
        engine = unnamed(None if place == "disk" else os.fdopen(run_json._memory_file(), "wb"))
        files.callback(os.close, os.dup(engine))
        if hasattr(os, "memfd_create"):
            unnamed(os.fdopen(os.memfd_create("rows"), "wb"))
        own, refused = run_json._json_temporary(files, str(tmp_path)), []
        for _ in range(2):
            with pytest.raises(run_json.RunFailure) as caught:
                own.write("1" * 3 * MIB)
            refused.append((caught.value.code, caught.value.code_args))
        used = sum(os.fstat(number).st_blocks * 512 for number in (engine, own.fileno()))
    assert 2 * MIB < used <= 3 * MIB  # at most 1 MiB above the limit, as in the engine
    assert refused == 2 * [("run_resource_quota_exceeded", {
        "resource": "scratch_bytes", "stage": "assembly", "artifact": "json", "limit": 2 * MIB,
        "used": used, "requested": own.window, "peak": used})]


@pytest.mark.parametrize("option", [["--work-files", "memory"], ["--work-files=memory"], []],
                         ids=["option", "option in one word", "environment"])
def test_the_program_that_watches_a_run_finds_the_place_of_the_files_in_the_variable(monkeypatch, option):
    monkeypatch.setenv(PLACE_ENV, "disk" if option else "memory")
    found = []
    monkeypatch.setitem(sys.modules, "pineforge_report_supervise", types.SimpleNamespace(
        direct_arguments=list, main=lambda tokens: found.append((os.environ[PLACE_ENV], tokens)) or 0))
    tokens = ["--so", "unused.so", *option, "--report-channel", "supervised/v1"]
    assert run_json._host_main(tokens) == 0
    assert found == [("memory", tokens)]


@pytest.mark.parametrize("by_flag", [True, False], ids=["flags", "environment"])
def test_a_plan_beside_a_report_channel_opens_none_and_counts_its_program(monkeypatch, capfd, by_flag):
    options = ["--chart-bars", "5", "--memory-plan"]
    alone = bars.invoke(monkeypatch, *options, library=planned(bars.Library()))[1]
    if by_flag:
        options += ["--report-channel", "supervised/v1", "--terminal-status-fd=9"]
    else:
        monkeypatch.setenv("PINEFORGE_REPORT_CHANNEL", "supervised/v1")
    monkeypatch.setitem(sys.modules, "pineforge_report_supervise", None)  # importing it is an error
    own_output = os.dup(1)
    try:
        status = run_json._host_main(["--so", "unused.so", *options])
    finally:
        os.dup2(own_output, 1)  # the host frame leaves native output on the error output
        os.close(own_output)
    text, errors = capfd.readouterr()
    assert (status, errors) == (0, ""), text
    channel, formula = 48 * MIB, alone["formula"]
    assert json.loads(text) == {
        **alone, **{name: alone[name] + channel for name in (
            "container_bytes", "container_bytes_without_trades", "container_refused_below_bytes",
            "container_disk_bytes")},
        "formula": {**formula, "container_fixed_bytes": formula["container_fixed_bytes"] + channel}}


# --- one limit for a container -----------------------------------------------------

def in_mib(size):
    """A size as the sentences about a container write it."""
    return f"{size // MIB} MiB ({size} bytes)"


def rooms(plan, bar_files):
    """From a plan without the option: the smallest container, what each container keeps for neither
    share, with the small files, and the rooms that the plan has for the program and for its files."""
    program, files = plan["total_bytes"] - plan["minimum_bytes"], plan["files_bytes"] - bar_files
    kept = plan["container_bytes"] - plan["total_bytes"] - files
    return whole(kept + plan["minimum_bytes"]), kept, program, files


def counted_plan(monkeypatch, count, *options, area=None, channel=False):
    """A plan for so many bars of the chart. With an area it is one of the closed profile, and 0
    stands for an area that nobody has made yet. With `channel` it stands beside a report channel."""
    library = planned(bars.Library())
    library.strategy_set_scratch_tables_v1 = lambda *args: 0
    if area is not None:
        options = (*options, "--profile", "jailed")
    with monkeypatch.context() as patch:
        if area:
            patch.setenv("PF_SCRATCH_ARENA_BYTES", str(area))
        if channel:  # as the host frame leaves it
            patch.setattr(run_json, "_PLANNED_CHANNEL", frozenset({"--report-channel"}))
        status, plan, stderr, _ = bars.invoke(
            patch, *(() if count is None else ("--chart-bars", count)), "--memory-plan", *options,
            library=library)
    assert (status, stderr) == (0, ""), plan
    return plan


def into_a_file(tmp_path, monkeypatch, library, *options, kept):
    """The status and the text of a run whose report goes behind so many bytes of a file."""
    chart, report = bars.csv_file(tmp_path), tmp_path / "report.json"
    report.write_bytes(b" " * kept)
    with monkeypatch.context() as patch, report.open("a", encoding="utf-8") as output, \
            contextlib.redirect_stdout(output):
        patch.setattr(run_json, "load_strategy", lambda path: library)
        patch.setattr(run_json.time, "time", lambda: 10.)
        status = run_json.main(["--so", "unused.so", "--ohlcv", str(chart), *options])
    return status, report.read_bytes()[kept:].decode()


@pytest.fixture
def no_disk(tmp_path, monkeypatch):
    """A container without a disk, on a machine that has one: every folder counts as memory. The
    machine's own container is left out."""
    monkeypatch.setattr(run_json, "_files_in_memory", lambda folder: True)
    monkeypatch.setattr(run_json, "_CONTAINER_GROUP", str(tmp_path / "no group"))


@pytest.mark.parametrize("channel", [False, True], ids=["alone", "beside a report channel"])
@pytest.mark.parametrize("count", [CHART, 1_000_000], ids=["short chart", "long chart"])
def test_a_container_is_shared_out_to_the_last_byte(monkeypatch, no_disk, count, channel):
    """At the size that the plan names both shares are the numbers of auto, and a larger container
    takes from neither. A short chart leaves little in files, a long one more than the program's room.
    Beside a report channel the share for files has two parts: one is for its copy of the report."""
    usual, parts = counted_plan(monkeypatch, count, channel=channel), {}
    assert not {*SHARES, "report_channel_limit"} & set(usual)
    smallest, kept, program, files = rooms(usual, count * 48)
    around = usual["container_bytes"]
    assert (program, files) == (FREE, count * (1_856 + 704))
    assert usual["container_refused_below_bytes"] == smallest

    def shares(size):
        plan = counted_plan(monkeypatch, count, CONTAINER, size, channel=channel)
        assert ("report_channel_limit" in plan) == channel
        parts[size] = plan["work_file_limit"], plan.get("report_channel_limit", 0)
        both = plan["process_memory_limit"], sum(parts[size])
        # The small files stand in what is kept and in the share for files.
        assert plan["container_memory_limit"] == size == kept - SMALL_FILES + sum(both)
        assert both[0] >= usual["minimum_bytes"] and both[1] >= SMALL_FILES
        return both

    wanted = usual["total_bytes"], SMALL_FILES + files
    small, half, full, more, far = (shares(size) for size in (
        smallest, (smallest + around) // 2, around, around + 10_000_001, 8 * around))
    assert full == wanted
    # Below that size neither share is above its usual number, above it both get half of the rest.
    assert all(share <= most for both in (small, half) for share, most in zip(both, wanted))
    assert [share - usually for share, usually in zip(more, wanted)] == [5_000_000, 5_000_001]
    assert far[1] - wanted[1] == 7 * around // 2
    steps = [shares(around + step * MIB) for step in range(-3, 4)]
    assert all(before <= after for one, two in zip(steps, steps[1:]) for before, after in zip(one, two))
    if channel:
        # The copy has the room of a report with a trade on every bar, and each part has half of the
        # small files.
        copy, ordered = SMALL_FILES // 2 + count * 704, [parts[size] for size in sorted(parts)]
        assert parts[around] == (wanted[1] - copy, copy) and min(ordered[0]) >= SMALL_FILES // 2
        assert all(before <= after for one, two in zip(ordered, ordered[1:])
                   for before, after in zip(one, two))


class Watched(sinks.SinkLibrary):
    """It notes both limits that the run finds: that of its work files and that of the system."""

    def run(self, *args):
        self.found = os.environ.get(WORK_ENV), resource.getrlimit(resource.RLIMIT_DATA)
        super().run(*args)


def test_in_its_usual_container_a_run_has_both_numbers_of_auto(tmp_path, monkeypatch, host, no_disk):
    def ended(*options):
        status, text, stderr, library = run_of(
            tmp_path, monkeypatch, *options, library=with_stores(planned(Watched())))
        assert (status, stderr) == (0, ""), text
        return text, library.stores, library.found

    size = str(plan_of(tmp_path, monkeypatch)[0]["container_bytes"])
    files = plan_of(tmp_path, monkeypatch, CONTAINER, size)[0]["work_file_limit"]
    apart = ended("--process-memory-limit", "auto", "--work-file-limit", str(files))
    assert ended(CONTAINER, size) == apart
    monkeypatch.setenv(CONTAINER_ENV, size)
    assert ended() == apart
    monkeypatch.setenv(CONTAINER_ENV, "1")  # the flag wins
    assert ended(CONTAINER, size) == apart
    # After the run as the host had set it.
    assert WORK_ENV not in os.environ and host.now[resource.RLIMIT_DATA] == (NO_LIMIT, NO_LIMIT)


def test_a_limit_for_the_program_alone_stays_inside_a_limited_container_without_a_disk(
        tmp_path, monkeypatch, host, no_disk):
    """The files lie in that container too, and the system would end the run without a word. So the run has
    what the option for the container gives it. A smaller number of the caller stays the limit of the
    program, and the files get what it leaves."""
    def ended(*options):
        status, text, stderr, library = run_of(
            tmp_path, monkeypatch, *options, library=with_stores(planned(Watched())))
        assert status == 0, text
        return stderr, text, library.stores, library.found

    size = plan_of(tmp_path, monkeypatch)[0]["container_bytes"]
    shares = plan_of(tmp_path, monkeypatch, CONTAINER, str(size))[0]
    _, *inside = ended(CONTAINER, str(size))
    (tmp_path / "memory.max").write_text(f"{size}\n")
    monkeypatch.setattr(run_json, "_CONTAINER_GROUP", str(tmp_path))
    for options in (("auto",), (str(1 << 40),), ("auto", "--work-file-limit", "auto")):
        said, *same = ended("--process-memory-limit", *options)
        assert same == inside and said.count("\n") == 1, options
        assert said.startswith("run_json: --process-memory-limit holds the program alone")
        assert said.endswith(f"are memory too, so its container of {in_mib(size)} holds both\n")
    smaller = shares["process_memory_limit"] - 8 * MIB
    _, text, _, found = ended("--process-memory-limit", str(smaller))
    assert text == inside[0]
    assert found == (str(shares["work_file_limit"] + 8 * MIB), (private(smaller), NO_LIMIT))
    # One that is too small for the program is refused with its own words.
    status, text, _, _ = run_of(tmp_path, monkeypatch, "--process-memory-limit", "1")
    assert refusal(status, text, 1, "setting_rejected", {
        "input": "process_memory_limit", "reason": "value_below_minimum",
        "minimum_bytes": str(shares["minimum_bytes"])}).endswith("raise --process-memory-limit")


@pytest.mark.parametrize("places,room,ending", [
    (0, "this run whatever its orders do", ""),
    (1 << 7, "all that is counted of this run", "; not counted in full: waiting orders")],
    ids=["all counted", "not in full"])
def test_the_sizes_in_the_refusal_are_enough_and_a_byte_less_is_refused_before_a_bar(
        tmp_path, monkeypatch, host, no_disk, places, room, ending):
    def forbidden(path):
        raise AssertionError("a bar was read")

    def library():
        return with_stores(planned(sinks.SinkLibrary(), open_places=places))

    plain = run_of(tmp_path, monkeypatch, library=library())
    plan = plan_of(tmp_path, monkeypatch, library=library())[0]
    bar_files = (tmp_path / "chart.csv").stat().st_size
    smallest = rooms(plan, bar_files)[0]
    with monkeypatch.context() as patch:
        patch.setattr(run_json, "load_bars", forbidden)
        status, text, _, used = run_of(
            tmp_path, monkeypatch, CONTAINER, str(smallest - 1), library=library())
    said = refusal(status, text, 1, "setting_rejected", {
        "input": "container_memory_limit", "reason": "value_below_minimum",
        "minimum_bytes": str(smallest)})
    # expectation corrected: "needs at least" the smallest container -> the size with room for the run
    # first, because a run in the smallest one can still end for its files.
    # docs/pages/memory-management.md: "The message names the size to order first".
    usual, bare = in_mib(plan["container_bytes"]), in_mib(plan["container_bytes_without_trades"])
    assert said.startswith(
        f"the container has {in_mib(smallest - 1)}. One of {usual} has room for {room}, with up to "
        f"{CHART} closed trades: without one it takes {bare}, and each adds up to "
        f"{plan['container_bytes_per_trade']} bytes. Below {in_mib(smallest)} the run does not start: "
        f"program {PROGRAM}, ")
    for part in (f"stores {SMALLEST}", f"bar files {bar_files}", f"small files {SMALL_FILES}",
                 f"beside the program {8 * MIB}"):
        assert part in said
    assert said.endswith(f"; give the run a larger container{ending}") and "--" not in said
    assert used.stores == [] and host.changes == []
    for words in ("One of", "Below"):
        asked = int(re.search(rf"{words} (\d+) MiB", said)[1]) * MIB
        enough = run_of(tmp_path, monkeypatch, CONTAINER, str(asked), library=library())
        assert enough[0] == 0 and enough[:3] == plain[:3]


@pytest.mark.parametrize("disk", [True, False], ids=["with a disk", "without one"])
def test_a_container_is_refused_only_without_room_for_the_same_three(tmp_path, monkeypatch, host, disk):
    """In the smallest container the program has all that is left. Without a disk the files have the room
    of the small ones there."""
    monkeypatch.setattr(run_json, "_CONTAINER_GROUP", str(tmp_path / "no group"))
    monkeypatch.setattr(run_json, "_files_in_memory", lambda folder: not disk)

    def library():
        return with_stores(planned(sinks.SinkLibrary(), **LARGE))

    usual = plan_of(tmp_path, monkeypatch, library=library())[0]
    kept = usual["container_disk_bytes"] - usual["total_bytes"] if disk else \
        rooms(usual, (tmp_path / "chart.csv").stat().st_size)[1]
    smallest = whole(kept + usual["minimum_bytes"])
    assert disk or usual["container_refused_below_bytes"] == smallest
    plan = plan_of(tmp_path, monkeypatch, CONTAINER, str(smallest), library=library())[0]
    assert [plan[name] for name in SHARES] == [smallest, None if disk else SMALL_FILES, smallest - kept]
    status, text, _, _ = run_of(tmp_path, monkeypatch, CONTAINER, str(smallest - 1), library=library())
    said = refusal(status, text, 1, "setting_rejected", {
        "input": "container_memory_limit", "reason": "value_below_minimum", "minimum_bytes": str(smallest)})
    assert f"room to work {12 * MIB}, bar files " in said


def test_the_files_that_the_command_names_lie_in_the_container(tmp_path, monkeypatch):
    strategy, source = tmp_path / "strategy.so", tmp_path / "strategy.cpp"
    source.write_bytes(b"/" * 100_000)

    def smallest(size):
        strategy.write_bytes(bytes(size))
        status, failure, _, _ = bars.invoke(
            monkeypatch, "--so", strategy, "--ohlcv", bars.csv_file(tmp_path), CONTAINER, 1,
            library=planned(bars.Library()))
        assert (status, failure["code"]) == (1, "setting_rejected"), failure
        return int(failure["args"]["minimum_bytes"])

    assert smallest(5 * MIB) == smallest(2 * MIB) + 3 * MIB
    formula = counted_plan(monkeypatch, CHART, "--so", strategy, "--generated-cpp", source)["formula"]
    assert formula["container_fixed_bytes"] - formula["fixed_bytes"] == 12 * MIB + 2 * MIB + 100_000


def test_on_a_disk_the_files_of_a_run_have_no_share_of_its_container(tmp_path, monkeypatch, host):
    """Five bars have room for few trades, and this run closes 20,000. On a disk they take nothing of
    the container, so also in the smallest one the run ends as without a limit, and the program has all
    that is left beside it."""
    def ended(*options):
        return run_of(tmp_path, monkeypatch, *options,
                      library=with_stores(planned(Watched(pnls=(1.,) * 20_000))))

    usual, end = plan_of(tmp_path, monkeypatch)[0], KEYS.index("open")
    beside = usual["container_disk_bytes"] - usual["total_bytes"]
    smallest, plain = whole(beside + usual["minimum_bytes"]), ended()
    for size in (smallest, usual["container_disk_bytes"]):
        limited = ended(CONTAINER, str(size))
        assert limited[:3] == plain[:3] and plain[0] == 0, limited[1][:2000]
        assert limited[3].found == (None, (private(size - beside), NO_LIMIT))
        plan = plan_of(tmp_path, monkeypatch, CONTAINER, str(size))[0]
        assert list(plan) == [*KEYS[:end], *SHARES, *KEYS[end:]]
        assert plan == {**usual, "stores": plan["stores"], **dict(zip(SHARES, (size, None, size - beside)))}
    status, text, _, _ = ended(CONTAINER, str(smallest - 1))
    assert refusal(status, text, 1, "setting_rejected", {
        "input": "container_memory_limit", "reason": "value_below_minimum",
        "minimum_bytes": str(smallest)}).startswith(
            f"the container has {in_mib(smallest - 1)}. One of {in_mib(usual['container_disk_bytes'])} has room "
            f"for this run whatever its orders do. Below {in_mib(smallest)} the run does not start: "
            f"program {PROGRAM}, ")


def test_only_bars_that_are_memory_take_room_beside_a_disk(monkeypatch, memory_folder):
    size, bar_files = 1 << 30, 3 * MIB
    with tempfile.TemporaryDirectory(dir=run_json._disk_report_directory()) as disk:
        for folder, counted in ((disk, 0), (memory_folder, bar_files)):
            chart = Path(folder, "chart.bin")
            chart.write_bytes(bytes(bar_files))
            plan = counted_plan(monkeypatch, None, "--ohlcv-bin", chart, CONTAINER, size)
            kept = whole(plan["total_bytes"] + 12 * MIB + counted) - plan["total_bytes"]
            assert (plan["work_file_limit"], plan["process_memory_limit"]) == (None, size - kept), folder
    # One file of the run in memory, and all of them count.
    plan = counted_plan(monkeypatch, CHART, "--report-sink", Path(memory_folder, "rows"), CONTAINER, size)
    assert plan["work_file_limit"] is not None


def test_where_nothing_tells_the_word_of_the_user_counts(tmp_path, monkeypatch):
    monkeypatch.setattr(run_json, "_files_in_memory", lambda folder: None)
    size = str(plan_of(tmp_path, monkeypatch)[0]["container_bytes"])
    for options, unknown in (((), True), (("--work-files", "disk"), False)):
        plan = plan_of(tmp_path, monkeypatch, CONTAINER, size, *options)[0]
        assert (plan["work_file_limit"] is not None) is unknown
        status, text, said, _ = run_of(tmp_path, monkeypatch, CONTAINER, size, *options)
        assert status == 0, text
        assert said.count("nothing tells whether files in") == unknown
        assert (f"--work-files disk, or {PLACE_ENV}=disk" in said) is unknown


def test_the_files_of_a_run_stop_at_their_share_and_the_sentence_names_the_container(
        tmp_path, monkeypatch, no_disk):
    """The files never take more than their share and the last MiB before the sum is taken again.
    Five bars have room for few trades, and a much larger container has room for all of these."""
    may_write, sums = run_json._may_write, []

    def watched(count):
        memory = run_json._PROCESS_MEMORY
        sums.append(sum(size for file, size in memory.open_files().items()
                        if file not in memory.files_before))
        return may_write(count)

    def ended(*options):
        return run_of(tmp_path, monkeypatch, *options,
                      library=with_stores(planned(sinks.SinkLibrary(pnls=(1.,) * 20_000))))

    size = plan_of(tmp_path, monkeypatch)[0]["container_bytes"]
    share = plan_of(tmp_path, monkeypatch, CONTAINER, str(size))[0]["work_file_limit"]
    plain = ended()
    assert plain[0] == 0 and ended(CONTAINER, str(size + 200 * MIB))[:3] == plain[:3]
    monkeypatch.setattr(run_json, "_may_write", watched)
    status, text, _, _ = ended(CONTAINER, str(size))
    args = json.loads(text)["args"]
    # expectation corrected: the sentence went no further than the container -> it goes on with the
    # closed trades, because the run had made more of them than have room. One of the rows is open.
    # docs/pages/memory-management.md: "the message says so and names the option".
    assert refusal(status, text, 1, "run_resource_quota_exceeded", args) == (
        f"the run's work files need more than their limit of {share} bytes; their share of a container "
        f"of {in_mib(size)} is {in_mib(share)}: give the run a larger container; there is room for "
        f"{CHART} closed trades, and the run had made 19999: say with --closed-trades how many it can make")
    assert (args["resource"], args["limit"]) == ("scratch_bytes", share)
    assert share < args["used"] <= share + MIB and max(sums) <= share + MIB


def test_a_report_that_no_longer_fits_is_refused_before_its_first_byte(tmp_path, monkeypatch, no_disk):
    """The report goes into a file whose older bytes count too. All other files have room."""
    size = plan_of(tmp_path, monkeypatch)[0]["container_bytes"]
    share = plan_of(tmp_path, monkeypatch, CONTAINER, str(size))[0]["work_file_limit"]
    (status, report), (refused, text) = (into_a_file(
        tmp_path, monkeypatch, with_stores(planned(sinks.SinkLibrary())), CONTAINER, str(size), kept=kept)
        for kept in (share - MIB, share))
    assert status == 0 and json.loads(report)["summary"]["total_trades"] == 2
    args = json.loads(text)["args"]
    said = refusal(refused, text, 1, "run_resource_quota_exceeded", args)
    assert said.endswith(f"of {in_mib(size)} is {in_mib(share)}: give the run a larger container")
    assert [args[name] for name in ("resource", "stage", "artifact", "limit", "requested")] == [
        "scratch_bytes", "publication", "stdout", share, len(report)]
    assert share < args["used"] <= share + MIB


@pytest.mark.parametrize("newer", [True, False], ids=["newer files", "older files"])
@pytest.mark.parametrize("limit,sent", [(100, 4), (1_000, 0), (None, 0)],
                         ids=["little room", "much room", "no limit"])
@pytest.mark.parametrize("copy", [False, True], ids=["report", "copy of a report channel"])
def test_a_report_in_a_file_does_not_fill_its_container(tmp_path, monkeypatch, newer, limit, sent, copy):
    """The programs of the container have 36 MiB. A report of 32 MiB goes to the disk after each eighth of
    the rest, and so does the copy that a report channel keeps. The memory of the container is looked at
    behind each of these and never in front of one, because the system holds a writer by what it sees."""
    (tmp_path / "memory").mkdir()
    names, word = (("memory.max", "memory.stat"), "anon") if newer else (
        ("memory/memory.limit_in_bytes", "memory/memory.stat"), "rss")
    for name, text in zip(names, (f"{limit * MIB if limit else MOST_PAGES}\n",
                                  f"{word} {36 * MIB}\nshmem 0\nmapped_file 1\n")):
        (tmp_path / name).write_text(text)
    monkeypatch.setattr(run_json, "_CONTAINER_GROUP", str(tmp_path))
    report, calls, usual = "1" * (32 * MIB), [], open

    def opened(path, *given, **options):
        file = usual(path, *given, **options)
        if str(path).endswith("memory.stat"):
            calls.append("look")
        return file

    monkeypatch.setattr("builtins.open", opened)
    monkeypatch.setattr(os, "fdatasync", lambda file: calls.append((file, os.fstat(file).st_size)))
    with (tmp_path / "report").open("wb" if copy else "w") as output:
        if copy:
            pages = supervise.WaitingPages(str(tmp_path))
            for _ in range(32):
                output.write(b"1" * MIB)
                pages.wrote(output, MIB)
        else:
            with run_json._ProcessMemory(), contextlib.redirect_stdout(output):
                assert run_json._write_report(io.StringIO(report)) == 0
        gone = [((output.fileno(), 8 * MIB * (i + 1)), "look") for i in range(sent)]
        assert calls == ["look"] * (limit is not None) + [call for pair in gone for call in pair]
    assert (tmp_path / "report").read_text() == report


@pytest.mark.parametrize("options", [(), ("--bench", "--warmup", "0", "--repeats", "1")],
                         ids=["run", "benchmark"])
def test_the_engine_s_own_sentence_about_files_names_the_container_too(
        tmp_path, monkeypatch, no_disk, options):
    size = 1 << 30
    share = plan_of(tmp_path, monkeypatch, CONTAINER, str(size))[0]["work_file_limit"]
    failed = ("run_resource_quota_exceeded", {
        "resource": "scratch_bytes", "stage": "execution", "artifact": "table", "limit": share,
        "used": share + 4096, "requested": 4096, "peak": share + 4096})
    library = with_stores(planned(jailed.ProfileLibrary(fail_run=failed)))
    told = f"the run's work files need more than their limit of {share} bytes"
    library.strategy_get_last_error = lambda state: (
        f"{told}; raise --work-file-limit".encode() if library.failure else b"")
    status, text, _ = jailed.invoke(tmp_path, monkeypatch, library, CONTAINER, str(size), *options)
    assert refusal(status, text, 1, *failed) == (
        f"{told}; their share of a container of {in_mib(size)} is {in_mib(share)}: "
        "give the run a larger container")


@pytest.mark.parametrize("options,named", [((), ""), ((TRADES, "1"), (
    " The plan reckoned with 1 closed trades, and the run made 2: "
    "name their number with --closed-trades."))], ids=["room for all", "room for fewer"])
def test_a_run_with_more_in_its_files_than_their_plan_goes_on_and_names_the_option(
        tmp_path, monkeypatch, large_files, options, named):
    # expectation corrected: the run ends with run_resource_quota_exceeded -> the same report and a line,
    # because docs/pages/memory-management.md now says that this number ends no run.
    plain = run_of(tmp_path, monkeypatch)
    status, text, stderr, _ = run_of(tmp_path, monkeypatch, "--work-file-limit", "auto", *options)
    assert (status, text) == plain[:2] and large_files(stderr)[1] == named


def pipe_of(path):
    """A new pipe with a name, which gives the bytes of this file to whoever reads it."""
    pipe = path.with_name(f"pipe{len(list(path.parent.iterdir()))}.csv")
    os.mkfifo(pipe)
    threading.Thread(target=pipe.write_bytes, args=(path.read_bytes(),), daemon=True).start()
    return pipe


def test_a_run_that_nobody_can_count_ahead_goes_on_without_a_plan(tmp_path, monkeypatch):
    """Bars from a pipe where the files of the run are memory, and a library that is older than the plan."""
    auto, chart = ("--work-file-limit", "auto"), bars.csv_file(tmp_path, count=5)
    said = "run_json: the files of this run can't be compared with a plan, because a memory plan "
    for in_memory in (True, False):
        # expectation corrected: a line for the bars of every pipe -> only without a disk, because
        # docs/pages/memory-management.md now says that they go into a file first.
        pipe = pipe_of(chart)
        monkeypatch.setattr(run_json, "_files_in_memory", lambda folder, known=in_memory: known)
        status, document, stderr, library = bars.invoke(
            monkeypatch, "--ohlcv", pipe, *auto, library=planned(bars.Library()))
        line = f"{said}needs regular bar files, got {pipe}\n" if in_memory else ""
        assert (status, stderr, len(library.rows[-1])) == (0, line, 5 * 48), document
    status, document, stderr, _ = bars.invoke(monkeypatch, "--ohlcv", chart, *auto, library=bars.Library())
    assert (status, stderr) == (0, f"{said}requires strategy_memory_plan_v1; rebuild the strategy library\n"), \
        document


def test_a_run_that_ends_at_a_limit_of_the_user_names_no_plan(tmp_path, monkeypatch):
    failed = ("run_resource_quota_exceeded", {
        "resource": "scratch_bytes", "stage": "execution", "artifact": "table", "limit": 8_000_000,
        "used": 8_004_096, "requested": 4096, "peak": 8_004_096})
    library = with_stores(planned(jailed.ProfileLibrary(fail_run=failed)))
    status, text, _ = jailed.invoke(tmp_path, monkeypatch, library, "--work-file-limit", "8000000", TRADES, "2")
    assert refusal(status, text, 1, *failed) == "scratch test failure"


MOST_PAGES = ((1 << 63) - 1) // mmap.PAGESIZE * mmap.PAGESIZE  # so the older file writes: no limit


@pytest.mark.parametrize("newer,older,limit", [
    ("536870912\n", None, 536_870_912), (None, "536870912\n", 536_870_912),
    ("536870912\n", "1048576\n", 536_870_912), ("max\n", "536870912\n", None),
    (None, f"{MOST_PAGES}\n", None), (None, None, None), ("512M\n", None, None),
    ("-1\n", None, None), ("", None, None)],
    ids=["newer file", "older file", "both files", "no limit", "no limit in the older file",
         "no file", "no number", "below zero", "empty"])
def test_auto_is_the_limit_that_the_system_has_set(tmp_path, monkeypatch, newer, older, limit):
    (tmp_path / "memory").mkdir()
    for name, text in (("memory.max", newer), ("memory/memory.limit_in_bytes", older)):
        if text is not None:
            (tmp_path / name).write_text(text)
    assert run_json._container_limit(str(tmp_path)) == limit
    monkeypatch.setattr(run_json, "_CONTAINER_GROUP", str(tmp_path))
    plan, _ = plan_of(tmp_path, monkeypatch, CONTAINER, "auto")
    status, text, _, library = run_of(tmp_path, monkeypatch, CONTAINER, "auto")
    if limit is not None:
        assert status == 0, text
        assert plan == plan_of(tmp_path, monkeypatch, CONTAINER, str(limit))[0]
    else:  # only a plan goes on
        assert [plan[name] for name in SHARES] == [None, None, None]
        assert "write its memory in bytes" in refusal(status, text, 2, *ARGUMENTS)
        assert library.calls == []


@pytest.mark.parametrize("options,variables,reason", [
    (["--process-memory-limit", "auto"], {}, "it sets both"),
    (["--work-file-limit", str(1 << 30)], {}, "it sets both"),
    ([], {LIMIT_ENV: str(1 << 30)}, "it sets both"), ([], {WORK_ENV: "auto"}, "it sets both"),
    ([], {"PF_SCRATCH_ARENA_FD": "5"}, "a scratch area without --profile jailed"),
    ([], {"PF_RUN_QUOTA_MODE": "managed"}, "a quota of the host")],
    ids=["program", "files", "program in the variable", "files in the variable", "area", "quota"])
@pytest.mark.parametrize("by_flag", [True, False], ids=["flag", "environment"])
def test_the_limit_of_a_container_stands_alone(
        tmp_path, monkeypatch, options, variables, reason, by_flag):
    for name, value in (variables if by_flag else {**variables, CONTAINER_ENV: str(1 << 30)}).items():
        monkeypatch.setenv(name, value)
    status, failure, _, library = bars.invoke(
        monkeypatch, "--ohlcv", bars.csv_file(tmp_path), *options,
        *((CONTAINER, 1 << 30) if by_flag else ()), library=planned(bars.Library()))
    assert (status, failure["code"], failure["args"]) == (2, *ARGUMENTS)
    assert f"{CONTAINER} cannot be combined with" in failure["error"] and reason in failure["error"]
    assert library.calls == []


@pytest.fixture
def memory_folder():
    """A folder whose files are memory."""
    with tempfile.TemporaryDirectory(dir="/dev/shm") as folder:
        yield folder


@pytest.mark.parametrize("disk", [False, True], ids=["in memory", "on a disk"])
def test_a_run_tells_its_report_channel_how_much_of_the_container_its_copy_may_take(
        tmp_path, monkeypatch, memory_folder, disk):
    """The program that watches a run keeps a copy of the report in the same container. The run
    hands it the plan's number for that copy and the size of the container, and nothing without this
    limit, nor where the copy lies on a disk. The report goes out as ever. Its files are the run's own,
    also where they are memory."""
    chart, size = bars.csv_file(tmp_path), 1 << 30
    monkeypatch.setattr(run_json, "_CONTAINER_GROUP", str(tmp_path / "no group"))
    if disk:
        monkeypatch.setattr(tempfile, "tempdir", run_json._disk_report_directory())
    else:
        monkeypatch.setattr(run_json, "_files_in_memory", lambda folder: True)

    def library():
        return with_stores(planned(bars.Library()))

    def supervised(*options):
        report, share = os.pipe(), os.pipe()
        # The number 5 belongs to a scratch area.
        given = [fcntl.fcntl(end, fcntl.F_DUPFD_CLOEXEC, 10) for _, end in (report, share)]
        for _, end in (report, share):
            os.close(end)
        with monkeypatch.context() as patch:
            patch.setattr(run_json, "load_strategy", lambda path: library())
            for name, value in (("PRODUCER", "supervised/v1"), ("CANDIDATE_FD", given[0]),
                                ("SHARE_FD", given[1])):
                patch.setenv(f"PINEFORGE_REPORT_{name}", str(value))
            status = run_json._host_main(["--so", "unused.so", "--ohlcv", str(chart), *options])
            if "PINEFORGE_REPORT_SHARE_FD" in os.environ:  # the run had no use for it
                os.close(given[1])
        with open(report[0], "rb") as text, open(share[0], "rb") as told:
            return status, json.loads(text.read()), told.read().decode()

    plan = counted_plan(monkeypatch, None, "--ohlcv", chart, CONTAINER, size, channel=True)
    plain = bars.mask_report(bars.invoke(monkeypatch, "--ohlcv", chart, library=library())[1])
    share = "" if disk else f"{plan['report_channel_limit']} {size}"
    assert disk or plan["report_channel_limit"]
    # expectation corrected: the limit for the program is refused here -> the run goes on, because
    # docs/pages/memory-management.md now says that files in memory come on top of it.
    for options, wanted in (((), ""), ((CONTAINER, str(size)), share),
                            (("--process-memory-limit", "auto", "--spill-dir", memory_folder), "")):
        status, report, told = supervised(*options)
        assert (status, told) == (0, wanted), report
        assert bars.mask_report(report) == plain


def test_a_file_tells_whether_its_folder_is_memory(tmp_path, memory_folder):
    assert run_json._files_in_memory(memory_folder) is True
    # The folder that a run takes by itself is on a disk.
    assert run_json._files_in_memory(None) is False
    # expectation corrected: False -> None for a folder that is not there, because
    # docs/pages/memory-management.md now says what a run does "when nothing tells".
    assert run_json._files_in_memory(tmp_path / "none") is None


@pytest.mark.parametrize("by_flag", [True, False], ids=["flag", "environment"])
def test_a_limit_for_the_program_alone_says_that_files_in_memory_come_on_top(
        tmp_path, monkeypatch, memory_folder, by_flag):
    plain, in_memory = run_of(tmp_path, monkeypatch)[:3], ("--spill-dir", memory_folder)
    if not by_flag:
        monkeypatch.setenv(LIMIT_ENV, "auto")
    limit = ("--process-memory-limit", "auto") if by_flag else ()
    # expectation corrected: refused -> the run goes on with one line, and so it does beside auto for the
    # files, because docs/pages/memory-management.md now says both.
    for options in ((), ("--work-file-limit", "auto")):
        status, text, said = run_of(tmp_path, monkeypatch, *in_memory, *limit, *options)[:3]
        assert (status, text) == plain[:2] and said.count("\n") == 1 and said.startswith("run_json: ")
        for part in ("--process-memory-limit holds the program alone",
                     f"in {memory_folder} the files of this run are memory too", f"{CONTAINER} in its place"):
            assert part in said
    # On a disk nobody says anything, nor where a number holds the files, nor for a plan.
    assert run_of(tmp_path, monkeypatch, *limit)[:3] == plain and plain[0] == 0
    assert run_of(tmp_path, monkeypatch, *in_memory, *limit, "--work-file-limit", str(1 << 30))[:3] == plain
    assert plan_of(tmp_path, monkeypatch, *in_memory, *limit)[0] == plan_of(tmp_path, monkeypatch, *limit)[0]


def test_a_run_without_a_limit_gets_one_line_where_its_files_count_in_the_container(
        tmp_path, monkeypatch, memory_folder):
    size, in_memory = 512 * MIB, ("--spill-dir", memory_folder)
    monkeypatch.setattr(run_json, "_CONTAINER_GROUP", str(tmp_path))

    def ended(*options, limit=size):
        (tmp_path / "memory.max").write_text(f"{limit}\n")
        return run_of(tmp_path, monkeypatch, *options)[:3]

    plain = ended(limit="max")
    assert plain[0] == 0 and plain[2] == ""
    assert ended() == ended(*in_memory, limit="max") == plain
    status, text, said = ended(*in_memory)
    assert (status, text) == plain[:2] and said.count("\n") == 1 and said.startswith("run_json: ")
    for part in (f"the container has {in_mib(size)}", "the files of this run count in it",
                 f"{CONTAINER} auto", f"{CONTAINER_ENV}=auto"):
        assert part in said
    # expectation corrected: no line beside --work-file-limit auto -> the same one, because
    # docs/pages/memory-management.md now says that auto limits nothing.
    assert ended(*in_memory, "--work-file-limit", "auto") == (status, text, said)
    for options in (("--work-file-limit", str(1 << 30)), (CONTAINER, "auto"),
                    ("--process-memory-limit", "auto", "--work-file-limit", str(1 << 30))):
        assert ended(*in_memory, *options) == plain
    assert ended(*in_memory, "--memory-plan")[2] == ""


def test_a_run_without_a_limit_gives_its_stores_what_fits_into_its_container(tmp_path, monkeypatch, host):
    """The sizes that the option would give them, and nothing else: no limit of the system, no share
    for files and no refusal. A limit of the caller wins. A run that can't be counted goes on as it is.
    Where the usual sizes fit whatever the script does, nobody counts."""
    group, plain = tmp_path / "group", run_of(tmp_path, monkeypatch)
    group.mkdir()
    monkeypatch.setattr(run_json, "_CONTAINER_GROUP", str(group))
    usual = plan_of(tmp_path, monkeypatch)[0]
    size = usual["container_disk_bytes"]
    room = 2 * (1024 * MIB + (tmp_path / "chart.csv").stat().st_size)

    def stores(limit, *options, library=None):
        """What such a run gives its stores, its text on the error output, and whether it has counted."""
        (group / "memory.max").write_text(f"{limit}\n")
        status, text, stderr, used = run_of(tmp_path, monkeypatch, *options, library=library)
        assert (status, text) == plain[:2], text[:2000]
        plan = getattr(used, "strategy_memory_plan_v1", None)
        return used.stores, stderr, plan is not None and plan.questions != []

    for limit in (size - 32 * MIB, size, size + 32 * MIB, room - 1):
        wanted = plan_of(tmp_path, monkeypatch, CONTAINER, str(limit))[0]["stores"]
        assert stores(limit) == ([wanted], "", True)
        assert stores(limit, "--work-file-limit", "auto") == ([wanted], "", True)
    assert host.changes == []
    assert stores(MIB) == ([SMALLEST], "", True)  # no container is too small
    # Room for everything, more than any machine has, and no limit.
    for limit in (room, 1 << 60, "max"):
        assert stores(limit) == ([], "", False)
    assert stores(size, "--memory-limit", str(8 * MIB)) == ([8 * MIB], "", False)
    older = with_stores(sinks.SinkLibrary())  # names no memory
    assert stores(size, library=older) == ([], "", False)


class Moving:
    """A library whose memory can go to files. It notes the limit that the system has for this program while
    the engine runs, and the former one that it is told."""
    possible, lifts = True, False

    def __init__(self, **options):
        self.during, self.former = [], []
        super().__init__(**options)

    def run(self, *args):
        self.during.append(resource.getrlimit(resource.RLIMIT_DATA)[0])
        super().run(*args)

    def pf_heap_files_v1(self, directory, moved_bytes, moves, lifted):
        if lifted is not None:
            lifted._obj.value = self.lifts
        return int(directory is not None and self.possible)

    def pf_heap_files_own_limit_v1(self, former):
        self.former.append(former.value)


class MovingLibrary(Moving, sinks.SinkLibrary):
    pass


class MovingProfile(Moving, jailed.ProfileLibrary):
    pass


@pytest.fixture
def container(tmp_path, monkeypatch):
    """A container with a disk, around this program alone with 50 MiB of private memory. Called with the size
    that its system shows."""
    group = tmp_path / "group"
    group.mkdir()
    monkeypatch.setattr(run_json, "_CONTAINER_GROUP", str(group))
    monkeypatch.setattr(run_json, "_has_process", lambda: True)
    monkeypatch.setattr(run_json, "_files_in_memory", lambda folder: False)
    monkeypatch.setattr(run_json, "_lies_on_disk", lambda *file: True)
    monkeypatch.setattr(run_json, "_memory_status", lambda: (50 * MIB, 60 * MIB))
    monkeypatch.setattr(run_json, "_copied_bars", lambda: 0)
    return lambda size: (group / "memory.max").write_text(f"{size}\n")


def test_the_engine_is_held_inside_its_container_while_it_runs(tmp_path, monkeypatch, host, container):
    """Only while it runs, because nothing else sends memory to files when there is no more. 12 MiB of the
    container stay beside the program. Its stores keep their usual sizes, and nobody counts."""
    plain, record = run_of(tmp_path, monkeypatch), tmp_path / "record.json"
    for size, private_bytes in (
            (512 * MIB, 500 * MIB - READ_ONLY - STACK),
            (64 * MIB, 62 * MIB)):  # too small for that: what the program has, and 12 MiB
        container(size)
        library = with_stores(planned(MovingLibrary()))
        assert run_of(tmp_path, monkeypatch, library=library)[:3] == plain[:3]
        assert (library.during, library.former) == ([private_bytes], [UNLIMITED])
        assert host.now[resource.RLIMIT_DATA] == (NO_LIMIT, NO_LIMIT)
        assert library.stores == library.strategy_memory_plan_v1.questions == []
        assert run_of(tmp_path, monkeypatch, "--memory-record", str(record),
                      library=planned(MovingLibrary()))[:3] == plain[:3]
        assert json.loads(record.read_text())["limit_bytes"] == private_bytes + READ_ONLY + STACK


def test_bars_from_a_pipe_leave_the_engine_inside_its_container(tmp_path, monkeypatch, container):
    """Nobody has asked for this limit, so nobody counts the bars and no file is made of them."""
    library, pipe = with_stores(planned(MovingLibrary())), pipe_of(bars.csv_file(tmp_path))
    monkeypatch.setattr(run_json, "_keep_pipe", lambda *given: pytest.fail("a file for the pipe"), raising=False)
    container(512 * MIB)
    assert bars.invoke(monkeypatch, "--ohlcv", pipe, library=library)[0] == 0
    assert library.during == [500 * MIB - READ_ONLY - STACK] and library.stores == []


def test_of_two_limits_the_smaller_one_holds_the_engine(tmp_path, monkeypatch, host, container):
    """The sizes that the user's limit gives the stores stay."""
    plain, own, large = run_of(tmp_path, monkeypatch), 500 * MIB - READ_ONLY - STACK, 1 << 30
    small = plan_of(tmp_path, monkeypatch)[0]["minimum_bytes"]
    share = plan_of(tmp_path, monkeypatch, CONTAINER, str(large))[0]["process_memory_limit"]
    for option, size, during, former in (
            ("--memory-limit", 8 * MIB, own, [UNLIMITED]),
            ("--process-memory-limit", large, own, [private(large)]), (CONTAINER, large, own, [private(share)]),
            ("--process-memory-limit", small, private(small), [])):
        container("max")
        alone = run_of(tmp_path, monkeypatch, option, str(size), library=with_stores(planned(MovingLibrary())))
        container(512 * MIB)
        beside = run_of(tmp_path, monkeypatch, option, str(size), library=with_stores(planned(MovingLibrary())))
        assert beside[:3] == alone[:3] == plain[:3]
        assert (beside[3].during, beside[3].former) == ([during], former), option
        assert beside[3].stores == alone[3].stores != []
        assert host.now[resource.RLIMIT_DATA] == (NO_LIMIT, NO_LIMIT)


@pytest.mark.parametrize("why", ["an older library", "nothing can go", "files are memory",
                                 "a call from another program", "a timing run"])
def test_nothing_is_held_where_nothing_may_go_to_files(tmp_path, monkeypatch, container, why):
    """Then the stores get the sizes that fit into the container. A timing run stays as it is. A program that
    calls this one keeps its memory as it was, because it may start children with fork()."""
    library, options = with_stores(planned(MovingLibrary())), ["--bench"] if why == "a timing run" else []
    if why == "an older library":
        monkeypatch.delattr(Moving, "pf_heap_files_v1")
    elif why == "nothing can go":
        library.possible = False
    elif why == "files are memory":
        monkeypatch.setattr(run_json, "_files_in_memory", lambda folder: True)
    elif why == "a call from another program":  # as this test is one
        monkeypatch.setattr(run_json, "_has_process", HAS_PROCESS)
    container(512 * MIB)
    assert run_of(tmp_path, monkeypatch, *options, library=library)[0] == 0
    assert set(library.during) == {NO_LIMIT} and library.former == []
    assert bool(library.stores) != bool(options)


@pytest.mark.parametrize("lifted", [False, True], ids=["no more could go to files", "nothing could go to files"])
def test_an_engine_without_memory_names_its_container(tmp_path, monkeypatch, container, lifted):
    """Where nothing could go to files the engine went on under the former limit. So the words are its own."""
    library = with_stores(planned(MovingProfile(fail_run=("out_of_memory", {}))))
    library.lifts = lifted
    container(512 * MIB)
    status, text, stderr = jailed.invoke(tmp_path, monkeypatch, library)
    said = refusal(status, text, 1, "out_of_memory", {})
    assert stderr == "" and said == ("scratch test failure" if lifted else (
        f"the run needed more memory than its container of {in_mib(512 * MIB)} has, and no more of it could "
        f"go to files in {run_json._disk_report_directory()}; give the run a larger container, or this disk "
        "more room"))


def test_behind_an_engine_that_had_room_no_failure_names_the_container(tmp_path, monkeypatch, container):
    library, build, later = planned(MovingLibrary()), run_json._build_sink_report, []

    def failing(*given, **options):
        later.append(run_json._memory_failure(("no memory", "out_of_memory", {})))
        return build(*given, **options)

    monkeypatch.setattr(run_json, "_build_sink_report", failing)
    container(512 * MIB)
    assert run_of(tmp_path, monkeypatch, library=library)[0] == 0
    assert NO_LIMIT not in library.during and later == [("no memory", "out_of_memory", {})]


def test_binary_bars_lie_on_top_of_the_limit_that_holds_the_engine(tmp_path, monkeypatch, container):
    """The system counts a mapped bar file as private memory, although it can take the pages back."""
    chart = tmp_path / "chart.bin"
    bars.pf_bars.convert_csv(bars.csv_file(tmp_path), chart, symbol="TEST", tf="1")
    monkeypatch.setattr(run_json, "_copied_bars", COPIED_BARS)
    before, library = COPIED_BARS(), planned(MovingLibrary())
    container(512 * MIB)
    assert bars.invoke(monkeypatch, "--ohlcv-bin", chart, library=library)[0] == 0
    assert library.during == [500 * MIB - READ_ONLY - STACK + before + mmap.PAGESIZE]


@pytest.mark.parametrize("profile,variables", [
    ("jailed", {}), ("unjailed", {"PF_SCRATCH_ARENA_FD": "5"}),
    ("unjailed", {"PF_RUN_QUOTA_MODE": "managed"})], ids=["closed profile", "area", "quota"])
def test_where_the_option_can_not_stand_nobody_asks_for_the_folder(
        tmp_path, monkeypatch, profile, variables):
    (tmp_path / "memory.max").write_text("536870912\n")
    monkeypatch.setattr(run_json, "_CONTAINER_GROUP", str(tmp_path))
    monkeypatch.setattr(run_json, "_files_in_memory", lambda folder: pytest.fail("asked"))
    for name, value in variables.items():
        monkeypatch.setenv(name, value)
    args = argparse.Namespace(profile=profile, spill_dir=None, validate_window_only=False)
    for limit in (None, "auto"):
        run_json._look_at_files(args, limit)


def test_a_plan_shows_the_shares_of_a_container_and_is_never_refused(tmp_path, monkeypatch, host, no_disk):
    usual, end = plan_of(tmp_path, monkeypatch)[0], KEYS.index("open")
    size = usual["container_bytes"]
    for stores, *shares in (
            (usual["stores"], size, SMALL_FILES + (1_856 + 704) * CHART, usual["total_bytes"]),
            (SMALLEST, 1, SMALL_FILES, 0)):
        plan, _ = plan_of(tmp_path, monkeypatch, CONTAINER, str(shares[0]))
        assert list(plan) == [*KEYS[:end], *SHARES, *KEYS[end:]]
        assert plan == {**usual, "stores": stores, **dict(zip(SHARES, shares))}
    assert host.changes == []


@pytest.mark.parametrize("channel", [False, True], ids=["alone", "beside a report channel"])
@pytest.mark.parametrize("count", [CHART, 200_000], ids=["short chart", "long chart"])
def test_the_plan_of_a_closed_run_names_an_area_that_fits_into_the_container(monkeypatch, count, channel):
    """A report channel keeps a copy of the report, which is a file of a closed run too. In its share
    it has half of the small files as well."""
    usual = counted_plan(monkeypatch, count, area=0, channel=channel)
    room, small = (count * 704, SMALL_FILES // 2) if channel else (0, 0)
    assert usual["files_bytes"] == count * 48 + room
    around, kept = usual["container_bytes"], usual["container_bytes"] - usual["total_bytes"] - room
    least = counted_plan(monkeypatch, count, area=AREA, channel=channel)["minimum_bytes"]
    smallest, rows = whole(kept + least), []
    assert usual["container_refused_below_bytes"] == smallest
    for size in (smallest, around - MIB, around, around + MIB, 2 * around):
        plan = counted_plan(monkeypatch, count, CONTAINER, size, area=0, channel=channel)
        area, limit = plan["scratch_area_bytes"], plan["process_memory_limit"]
        assert ("report_channel_limit" in plan) == channel
        copy = plan.get("report_channel_limit", 0) - small
        # The program has all that the container leaves beside that copy, its area in it.
        assert plan["container_memory_limit"] == size == kept + copy + limit
        assert "work_file_limit" not in plan and limit >= plan["minimum_bytes"]
        assert area >= AREA and area % MIB == 0 and plan["arena"] == area
        assert (plan["container_bytes"], plan["formula"]) == (around, usual["formula"])
        assert counted_plan(monkeypatch, count, CONTAINER, size, area=area, channel=channel) == plan
        rows.append((area, copy, limit - plan["minimum_bytes"]))
    # expectation corrected: FREE alone -> more than that for the long chart, because its smallest limit
    # lies below all that is counted. docs/pages/memory-management.md: "The smallest limit that this run
    # accepts: `program`, `bars`, `arena`, `outputs` and 12 MiB to work in".
    free = usual["total_bytes"] - usual["minimum_bytes"]
    assert free == FREE if count == CHART else free > FREE
    assert rows[2] == (usual["scratch_area_bytes"], room, free)
    areas, copies, _ = zip(*rows)
    assert list(areas) == sorted(areas) and list(copies) == sorted(copies)
    assert areas[-1] > areas[2] and (copies[-1] > copies[2]) == channel


def test_a_closed_run_takes_its_area_as_it_is(tmp_path, monkeypatch, host):
    def ended(*options, area=AREA, fail_run=None):
        monkeypatch.setenv("PF_SCRATCH_ARENA_BYTES", str(area))
        library = with_stores(planned(jailed.ProfileLibrary(fail_run=fail_run)))
        status, text, stderr = jailed.invoke(
            tmp_path, monkeypatch, library, "--profile", "jailed", *options)
        assert stderr == ""
        return status, text

    def smallest(area):
        status, text = ended(CONTAINER, "1", area=area)
        size = json.loads(text)["args"]["minimum_bytes"]
        refusal(status, text, 1, "setting_rejected", {
            "input": "container_memory_limit", "reason": "value_below_minimum", "minimum_bytes": size})
        return int(size)

    size, plain = smallest(AREA), ended()
    assert smallest(2 * AREA) >= size + AREA  # its spare grows with it
    plan = json.loads(ended(CONTAINER, str(size), "--memory-plan")[1])
    assert plan["scratch_area_bytes"] == AREA
    host.changes.clear()
    assert ended(CONTAINER, str(size)) == plain and plain[0] == 0
    assert host.changes[0] == (resource.RLIMIT_DATA, (
        plan["process_memory_limit"] - READ_ONLY - STACK - AREA, NO_LIMIT))
    # A full area, and a report into a file, for which a closed run has no room.
    full = ("report_sink_failed", {"reason": "arena_exhausted", "arena_bytes": AREA})
    status, text = ended(CONTAINER, str(size), fail_run=full)
    # expectation corrected: the sentence ended with "a larger container" -> it says who names its
    # size. docs/pages/memory-management.md: "it asks for the plan".
    assert refusal(status, text, 1, *full).endswith(
        f"asks for {AREA} (scratch_area_bytes) in a container of {in_mib(size)}: "
        "give the run a larger container; run the same command with --memory-plan: "
        "it names the size that holds this run")
    status, text = into_a_file(
        tmp_path, monkeypatch, with_stores(planned(jailed.ProfileLibrary())),
        "--profile", "jailed", CONTAINER, str(size), kept=SMALL_FILES)
    said = refusal(status, text, 1, "run_resource_quota_exceeded", json.loads(text)["args"])
    assert said.endswith(f"; in a container of {in_mib(size)} a closed run has only {in_mib(SMALL_FILES)} "
                         "for files outside its area: send its report into a pipe")


# --- the record --------------------------------------------------------------------

@pytest.mark.parametrize("by_flag", [True, False], ids=["flag", "environment"])
def test_the_record_is_one_line_after_the_last_byte(tmp_path, monkeypatch, host, by_flag):
    plain = run_of(tmp_path, monkeypatch)
    number = plan_of(tmp_path, monkeypatch)[0]["total_bytes"]
    record = tmp_path / "record.json"
    record.write_text("an older line\n")

    class Watched(sinks.SinkLibrary):
        def run(self, *args):
            self.found = record.read_text()  # an empty file: the program has not ended yet
            super().run(*args)

    # The peak stands for the moment it is read: how much of the report was out by then.
    monkeypatch.setattr(run_json, "_memory_status", lambda: (0, len(sys.stdout.getvalue())))
    if not by_flag:
        monkeypatch.setenv(RECORD_ENV, str(record))
    library = planned(Watched(), open_places=5)
    recorded = run_of(tmp_path, monkeypatch, *(("--memory-record", str(record)) if by_flag else ()),
                      library=library)
    assert recorded[0] == 0 and recorded[:3] == plain[:3]
    assert library.found == "" and host.changes == []
    # Two of the three trades are closed.
    assert record.read_text() == json.dumps({
        "version": 1, "number_bytes": number, "limit_bytes": None, "peak_bytes": len(plain[1]),
        "chart_bars": CHART, "feed_bars": [], "trades": 2, "open_places": 5, "code": None,
    }, separators=(",", ":")) + "\n"


@pytest.mark.parametrize("bytes_of_run,steps_of_run,told", [
    (700, 3, {"moved_bytes": 700, "moves": 3}), (0, 0, {})], ids=["moved", "had room"])
def test_the_record_says_what_of_this_run_went_to_files(
        tmp_path, monkeypatch, bytes_of_run, steps_of_run, told):
    """The library counts for the whole process, and an earlier run has moved something too."""
    record = tmp_path / "record.json"

    class Moving(sinks.SinkLibrary):
        gone = 5, 1

        def run(self, *args):
            self.gone = 5 + bytes_of_run, 1 + steps_of_run
            super().run(*args)

        def pf_heap_files_v1(self, directory, moved_bytes, moves, lifted):
            assert directory is None and lifted is None  # asks for the numbers alone
            moved_bytes._obj.value, moves._obj.value = self.gone
            return 0

    assert run_of(tmp_path, monkeypatch, "--memory-record", str(record), library=planned(Moving()))[0] == 0
    line = json.loads(record.read_text())
    assert {key: line[key] for key in ("moved_bytes", "moves") if key in line} == told


@pytest.mark.parametrize("chart,options,fail_run,code,counted", [
    ("chart.csv", ["--process-memory-limit", "1"], None, "setting_rejected", True),
    ("missing.csv", [], None, "chart_bars_unreadable", False),
    ("chart.csv", [], ("scratch_io_failed", {}), "scratch_io_failed", True)],
    ids=["refused limit", "missing file", "error in the run"])
def test_the_record_repeats_the_code_of_a_failure(
        tmp_path, monkeypatch, chart, options, fail_run, code, counted):
    bars.csv_file(tmp_path)
    record = tmp_path / "record.json"
    status, failure, _, _ = bars.invoke(
        monkeypatch, "--ohlcv", tmp_path / chart, "--memory-record", record, *options,
        library=planned(jailed.ProfileLibrary(fail_run=fail_run)))
    line = json.loads(record.read_text())
    assert status == 1 and line["code"] == failure["code"] == code
    assert line["trades"] is None and line["peak_bytes"] > 0
    assert (line["number_bytes"] is not None) is counted
    assert line["chart_bars"] == (CHART if counted else None)


def test_a_record_that_cannot_be_written_is_refused_at_the_start(tmp_path, monkeypatch):
    status, text, _, library = run_of(
        tmp_path, monkeypatch, "--memory-record", str(tmp_path / "missing" / "record.json"))
    said = refusal(status, text, 1, "run_request_invalid", {"option": "arguments"})
    assert "--memory-record" in said and library.calls == []


# --- a run whose memory ran out ----------------------------------------------------

@pytest.fixture
def reserves(monkeypatch):
    """What is left of the reserve each time a failure is written."""
    seen, write = [], run_json.write_failure

    def recorded(*args, **options):
        seen.append(run_json._PROCESS_MEMORY.reserve)
        return write(*args, **options)

    monkeypatch.setattr(run_json, "write_failure", recorded)
    return seen


@pytest.mark.parametrize("error", [MemoryError(), OSError(errno.ENOMEM, "Cannot allocate memory")],
                         ids=["python", "system"])
def test_a_refused_allocation_ends_as_out_of_memory(tmp_path, monkeypatch, reserves, error):
    class Exhausted(sinks.SinkLibrary):
        def run(self, *args):
            raise error

    library = with_stores(planned(Exhausted()))
    status, text, stderr, _ = run_of(
        tmp_path, monkeypatch, "--process-memory-limit", str(1 << 30), library=library)
    said = refusal(status, text, 1, "out_of_memory", {})
    assert text.count("\n") == 1 and stderr == ""
    for part in (str(1 << 30), f"program {PROGRAM}", f"stores {library.stores[0]}"):
        assert part in said
    assert said.endswith("; raise --process-memory-limit")
    assert reserves == [None]
    assert library.calls.count("strategy_create") == library.calls.count("strategy_free") == 2


def test_an_engine_without_memory_names_the_limit_and_what_was_open(tmp_path, monkeypatch, reserves):
    library = with_stores(planned(
        jailed.ProfileLibrary(fail_run=("out_of_memory", {})), open_places=0b101))
    status, text, stderr = jailed.invoke(
        tmp_path, monkeypatch, library, "--process-memory-limit", str(1 << 30))
    said = refusal(status, text, 1, "out_of_memory", {})
    # expectation corrected: the word engine -> one clause for each bit, because the sentence names
    # the option to raise and what was not counted in full.
    assert str(1 << 30) in said and said.endswith(
        "; raise --process-memory-limit; not counted in full: exit names, session texts")
    assert (stderr, reserves) == ("", [None])
    assert library.released == library.created


@pytest.mark.parametrize("small", [True, False], ids=["smallest container", "large container"])
def test_a_run_without_memory_names_its_share_of_the_container(
        tmp_path, monkeypatch, reserves, no_disk, small):
    """In a container that is smaller than the one of the plan it names that size too."""
    usual = plan_of(tmp_path, monkeypatch)[0]
    size = usual["container_refused_below_bytes"] if small else 1 << 30
    assert (size < usual["container_bytes"]) == small
    limit = plan_of(tmp_path, monkeypatch, CONTAINER, str(size))[0]["process_memory_limit"]
    library = with_stores(planned(
        jailed.ProfileLibrary(fail_run=("out_of_memory", {})), open_places=0b101))
    status, text, stderr = jailed.invoke(tmp_path, monkeypatch, library, CONTAINER, str(size))
    said = refusal(status, text, 1, "out_of_memory", {})
    assert f"its share of {in_mib(limit)} in a container of {in_mib(size)}, shared out as program " in said
    room = (f"; one of {in_mib(usual['container_bytes'])} has room for all that is counted of this run, "
            f"with up to {CHART} closed trades" if small else "")
    assert said.endswith(
        f"; give the run a larger container; not counted in full: exit names, session texts{room}")
    assert (stderr, reserves) == ("", [None])


@pytest.mark.parametrize("limited", [True, False])
def test_a_full_area_names_the_size_that_the_plan_has_for_it(tmp_path, monkeypatch, limited):
    monkeypatch.setenv("PF_SCRATCH_ARENA_BYTES", str(8 * MIB))
    full = ("report_sink_failed", {"reason": "arena_exhausted", "arena_bytes": 8 * MIB})
    library = with_stores(planned(jailed.ProfileLibrary(fail_run=full)))
    status, text, stderr = jailed.invoke(
        tmp_path, monkeypatch, library, "--profile", "jailed",
        *(("--process-memory-limit", "auto") if limited else ()))
    said = refusal(status, text, 1, *full)
    assert stderr == "" and said == "scratch test failure" + (
        f": the scratch area has {8 * MIB} bytes, the memory plan of this run asks for {AREA} "
        "(scratch_area_bytes)" if limited else "")


@pytest.mark.parametrize("limited", [True, False])
def test_a_limit_never_costs_a_report_its_fingerprint(tmp_path, monkeypatch, limited):
    def exhausted(*args, **options):
        raise MemoryError

    monkeypatch.setattr(run_json, "build_provenance", exhausted)
    extra = ("--process-memory-limit", str(1 << 30)) if limited else ()
    status, text, _, _ = run_of(tmp_path, monkeypatch, *extra)
    if limited:
        refusal(status, text, 1, "out_of_memory", {})
    else:  # best effort without a limit, as before
        assert status == 0 and json.loads(text)["fingerprint"] is None


def test_after_the_end_of_execution_a_limited_run_is_still_out_of_memory():
    phases = types.SimpleNamespace(writer=types.SimpleNamespace(phase="serialization"))
    failure = ("std::bad_alloc", "out_of_memory", {})
    assert (run_json._post_boundary_engine_failure(failure, phases)[1]
            == "report_post_execution_failed")
    with run_json._ProcessMemory() as memory:
        memory.limit = 1 << 30
        text, *answer = run_json._post_boundary_engine_failure(failure, phases)
    assert answer == ["out_of_memory", {}] and str(1 << 30) in text


def test_the_engine_s_words_about_long_names_stand_before_those_about_the_limit():
    names = ("names and comments of more than 15 characters stay in memory: those of 3 waiting orders "
             "and 2 open lots take 700 bytes, and this run has room for 600")
    with run_json._ProcessMemory() as memory:
        memory.limit = 1 << 30
        usual = run_json._memory_failure(("std::bad_alloc", "out_of_memory", {}))
        said = run_json._memory_failure((names, "out_of_memory", {}))
        assert memory.out_of_memory(said[0]) == said[0]  # told once, also by the last handler
    assert usual[0].startswith("the run needed more memory than its limit of ")
    assert said == (f"{names}; {usual[0]}", "out_of_memory", {})


@pytest.mark.parametrize("number,ran_out", [(errno.ENOMEM, True), (errno.ENOENT, False)])
def test_a_refused_map_is_found_behind_the_loader_s_words(number, ran_out):
    with pytest.raises(run_json.RunFailure) as refused:
        try:
            raise OSError(number, "map")
        except OSError:
            raise run_json._bars_unreadable("--ohlcv: chart.csv: map", "io") from None
    assert run_json._memory_ran_out(refused.value) is ran_out


# --- what a part is counted from -------------------------------------------------

def test_every_bar_file_counts_also_one_the_script_never_asks_for(tmp_path):
    chart = bars.csv_file(tmp_path, count=5)
    aux = bars.csv_file(tmp_path, "aux.csv", count=4)
    own = bars.csv_file(tmp_path, "own.csv", count=3)
    hour = bars.csv_file(tmp_path, "hour.csv", count=2)
    minute, _ = bars.binary_file(tmp_path, feed=True, name="minute.bin")  # two rows
    index = tmp_path / "symbols.json"
    index.write_text(json.dumps({
        "symbols": {"X:A": {"feeds": {"60": "hour.csv", "1": "minute.bin"}},
                    "X:B": {"feeds": {"60": "hour.csv"}}},
        "own_feeds": {"1": "own.csv"}}))
    args = argparse.Namespace(ohlcv=chart, ohlcv_bin=None, chart_bars=None, aux_security_feed=aux,
                              aux_security_input_tf="1", aux_bars=None, symbol_feeds=index,
                              max_symbol_feeds=None, so="unused.so", closed_trades=None)
    with run_json._ProcessMemory() as memory:
        memory.count_files(args)
    assert memory.symbol_rows == [2 + 2, 2]  # the record's feed_bars: all periods of a symbol
    # A close time beside each row of a feed; the engine copies the chart symbol's own rows.
    # expectation corrected: 4 bars of the auxiliary feed -> 5, because beside such a feed the engine
    # copies the chart, so the feed counts at least the chart's bars.
    assert memory.counts() == {
        "chart_bar_bytes": (48, 5), "closed_trade_bytes": (0, 5), "feed_bar_bytes": (48 + 8, 2 + 2 + 2),
        "own_feed_bar_bytes": (48 + 8 + 48, 3), "aux_bar_bytes": (48 + 48, 5),
        "symbol_bytes": (384 * 1024, 2), "feed_bytes": (64 * 1024, 4)}
    assert memory.bar_files == sum(
        path.stat().st_size for path in (chart, aux, own, hour, hour, minute))


@pytest.mark.parametrize("closed", [True, False], ids=["closed", "open"])
@pytest.mark.parametrize("end", ["\n", "\r", "\r\n"], ids=["lf", "cr", "crlf"])
def test_csv_rows_are_counted_as_the_loader_reads_them(tmp_path, end, closed):
    header = bars.HEADER.rstrip("\n") + end
    first = f"{bars.T0},100,102,99,101,"
    # The first row ends on the last byte of the first piece, so CRLF lies on both sides.
    first += "0" * (64 * 1024 - 2 - len(header) - len(first)) + "1"
    text = header + first + end + f"{bars.T0 + 60000},100,102,99,101,1" + (end if closed else "")
    assert text[64 * 1024 - 1] == end[0]
    path = tmp_path / "chart.csv"
    path.write_bytes(text.encode())
    with run_json._ProcessMemory() as memory:
        rows = memory.count_file(path, False, run_json.load_bars)
    assert rows == run_json.load_bars(path)[1] == 2
    assert memory.bar_files == len(text)


def test_the_program_counts_its_files_and_its_private_memory_only(tmp_path, monkeypatch):
    monkeypatch.undo()
    path = tmp_path / "data"  # mapped, but without code: no file of the program
    path.write_bytes(bytes(16 * MIB))
    before = run_json._program_bytes()
    with path.open("rb") as file, \
            mmap.mmap(-1, 16 * MIB, flags=mmap.MAP_PRIVATE | mmap.MAP_ANONYMOUS), \
            mmap.mmap(-1, 16 * MIB), \
            mmap.mmap(file.fileno(), 16 * MIB, access=mmap.ACCESS_READ):
        after = run_json._program_bytes()
    assert 16 * MIB <= after[0] - before[0] < 20 * MIB
    assert after[1:3] == before[1:3] and before[1] > before[2] > 0


def test_of_mapped_files_only_those_like_a_binary_chart_count_as_bars(tmp_path):
    path = tmp_path / "data"
    path.write_bytes(bytes(MIB))
    before = COPIED_BARS()
    with path.open("r+b") as file, \
            mmap.mmap(-1, MIB, flags=mmap.MAP_PRIVATE | mmap.MAP_ANONYMOUS), \
            mmap.mmap(file.fileno(), MIB), \
            mmap.mmap(file.fileno(), MIB, access=mmap.ACCESS_READ), \
            mmap.mmap(file.fileno(), MIB, access=mmap.ACCESS_COPY):
        assert COPIED_BARS() - before == MIB


def test_the_c_layout_matches_the_header():
    assert ctypes.sizeof(run_json.MemoryPlanInputC) == 72
    assert run_json.MemoryPlanInputC.bar_magnifier.offset == 32
    assert ctypes.sizeof(run_json.MemoryPlanC) == 128
    assert run_json.MemoryPlanC.open_places.offset == 72
    assert run_json.MemoryPlanC.open_lots.offset == 76
    assert run_json.MemoryPlanC.list_bytes.offset == 80
    assert run_json.MemoryPlanC.live_file_bytes.offset == 104
    assert run_json.MemoryPlanC.trade_name_bytes.offset == 112
    assert run_json.MemoryPlanC.trade_returned_bytes.offset == 120
