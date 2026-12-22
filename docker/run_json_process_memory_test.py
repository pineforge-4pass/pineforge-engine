"""The memory of the whole program: the plan before a run and the limit during it.

The strategy library is a stand-in, so the engine's own numbers are given by the test,
and the process's limits are only recorded. tests/test_run_json_process_memory.py runs
real strategies under the system's own limit and reads the kernel's peak.
"""
import argparse
import ctypes
import errno
import json
import mmap
from pathlib import Path
import resource
import sys
import types

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))

import run_json
import run_json_codes_test as codes
import test_run_json_bin as bars
import test_run_json_jailed_profile as jailed
import test_run_json_nonfinite_report as reports
import test_run_json_sink as sinks

MIB = 1024 * 1024
LIMIT_ENV = "PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES"
NO_LIMIT = resource.RLIM_INFINITY
PROGRAM = 64 * MIB  # 30 + 20 + 8 MiB in whole steps of 8 MiB
SMALLEST = 437_888  # the number docs/pages/memory-management.md gives for the stores
CHART = 5  # rows of the chart that sinks.invoke and jailed.invoke write
ENGINE = {"store_minimum_bytes": SMALLEST, "store_bytes": 50_000_000, "fixed_bytes": 1_000_000,
          "feed_bytes": 0, "request_bytes": 20_000, "position_bytes": 3_000, "order_bytes": 400,
          "script_bytes": 5, "list_bytes": 600_000}
PARTS = ["program", "bars", "reading", "engine", "arena", "report", "outputs", "spare"]
KEYS = PARTS + ["stores", "minimum_bytes", "total_bytes", "open"]
# The fixed pieces of the report files and one 1 MiB piece on its way out, three times.
REPORT = 6 * MIB + 64 * 1024 + 3 * MIB
EQUITY = CHART * 2 * 24  # kept for the caller when the stores have no limit


class EnginePlan:
    """strategy_memory_plan_v1 with the given answers in turn; the last one stays."""

    def __init__(self, *answers):
        self.answers = answers or ({},)
        self.questions = []

    def __call__(self, state, question, plan):
        asked, answer = question._obj, plan._obj
        assert (asked.struct_size, asked.version, answer.struct_size, answer.version) == (
            72, 1, 128, 1)
        self.questions.append((asked.chart_bars, asked.input_tf, asked.script_tf,
                               asked.bar_magnifier, asked.magnifier_samples))
        turn = min(len(self.questions), len(self.answers)) - 1
        for name, value in {**ENGINE, **self.answers[turn]}.items():
            setattr(answer, name, value)
        return 0


def planned(library, *answers):
    library.strategy_memory_plan_v1 = EnginePlan(*answers)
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
                    resource.RLIMIT_STACK: (8 * MIB, NO_LIMIT)}
        self.changes = []

    def getrlimit(self, name):
        return self.now[name]

    def setrlimit(self, name, values):
        self.now[name] = values
        self.changes.append((name, values))


@pytest.fixture(autouse=True)
def host(monkeypatch):
    """A program of 30 MiB private and 20 MiB mapped memory with a stack of 8 MiB."""
    for name in (jailed.PROFILE_ENV, "PINEFORGE_MEMORY_LIMIT_BYTES", LIMIT_ENV,
                 "PF_SCRATCH_ARENA_BYTES"):
        monkeypatch.delenv(name, raising=False)
    limits = HostLimits()
    monkeypatch.setattr(resource, "getrlimit", limits.getrlimit)
    monkeypatch.setattr(resource, "setrlimit", limits.setrlimit)
    monkeypatch.setattr(run_json, "_program_bytes", lambda: (30 * MIB, 20 * MIB, 40 * MIB))
    return limits


def plan_of(tmp_path, monkeypatch, *extra, library=None):
    library = planned(sinks.SinkLibrary()) if library is None else library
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
    assert list(plan) == KEYS
    size = (tmp_path / "chart.csv").stat().st_size
    assert (plan["program"], plan["bars"]) == (PROGRAM, CHART * 48)
    assert plan["reading"] == run_json._reading_bytes("chart", size, CHART)
    # expectation corrected: 1_023_405 -> 1_623_405, because the engine's sum has the script's lists now
    assert plan["engine"] == 1_623_405
    assert (plan["arena"], plan["outputs"], plan["open"]) == (0, 0, {})
    assert plan["report"] == REPORT + EQUITY
    assert plan["spare"] == 2 * MIB + sum(plan[name] for name in PARTS[:-1]) // 50
    assert plan["stores"] == 50_000_000
    assert plan["total_bytes"] == sum(plan[name] for name in PARTS) + plan["stores"]
    assert library.rows == [] and library.installed == []
    assert library.calls.count("strategy_create") == library.calls.count("strategy_free") == 2


def test_the_program_counts_at_least_what_its_start_has_used(tmp_path, monkeypatch):
    monkeypatch.setattr(run_json, "_program_bytes", lambda: (30 * MIB, 20 * MIB, 100 * MIB))
    assert plan_of(tmp_path, monkeypatch)[0]["program"] == 104 * MIB


def test_the_minimum_is_every_part_with_the_smallest_stores(tmp_path, monkeypatch):
    limited, _ = plan_of(tmp_path, monkeypatch, "--memory-limit", "50000000",
                         library=with_stores(planned(sinks.SinkLibrary())))
    assert limited["report"] == REPORT  # with a limit the equity curve stays in the stores
    assert limited["minimum_bytes"] == sum(limited[name] for name in PARTS) + SMALLEST
    assert plan_of(tmp_path, monkeypatch)[0]["minimum_bytes"] == limited["minimum_bytes"]


def test_the_engine_is_asked_twice_and_the_larger_answer_counts(tmp_path, monkeypatch):
    library = planned(sinks.SinkLibrary(), {"fixed_bytes": 5_000_000}, {
        "store_minimum_bytes": 600_000, "store_bytes": 60_000_000, "open_places": 5})
    plan, _ = plan_of(tmp_path, monkeypatch, "--input-tf", "1", "--script-tf", "5",
                      "--bar-magnifier", "true", "--magnifier-samples", "7", library=library)
    assert library.strategy_memory_plan_v1.questions == [(CHART, b"1", b"5", 1, 7)] * 2
    # expectation corrected: 5_023_405 -> 5_623_405, because the engine's sum has the script's lists now
    assert (plan["engine"], plan["stores"]) == (5_623_405, 60_000_000)
    assert plan["minimum_bytes"] >= plan["program"] + plan["engine"] + 600_000
    assert list(plan["open"]) == ["engine"] and "0x5" in plan["open"]["engine"]


def test_recorded_outputs_have_a_part(tmp_path, monkeypatch):
    library = planned(sinks.SinkLibrary(outputs=True))
    library.strategy_outputs_series_count = lambda state: 2
    plan, _ = plan_of(tmp_path, monkeypatch, "--outputs", library=library)
    manifest = sinks.outputs_reader().manifest()
    assert plan["outputs"] == 12 * len(manifest) + (3 + 2) * 128 * 1024 + MIB
    assert plan["report"] == REPORT + 2 * 64 * 1024 + EQUITY


def test_the_closed_profile_counts_its_area_whole(tmp_path, monkeypatch):
    monkeypatch.setenv("PF_SCRATCH_ARENA_BYTES", str(128 * MIB))
    library = planned(jailed.ProfileLibrary())
    status, text, stderr = jailed.invoke(
        tmp_path, monkeypatch, library, "--profile", "jailed", "--memory-plan")
    assert (status, stderr) == (0, ""), text
    plan = json.loads(text)
    assert (plan["arena"], plan["report"]) == (128 * MIB, MIB + EQUITY)
    assert list(plan["open"]) == ["report"]  # the report text is held until it is written
    assert not any(row[0] == "run" for row in library.history)
    assert library.released == library.created and len(library.created) == 2


def test_metrics_only_names_its_mapped_trade_rows(tmp_path, monkeypatch):
    plan, _ = plan_of(tmp_path, monkeypatch, "--metrics-only=auto")
    assert list(plan["open"]) == ["report"]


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


@pytest.mark.parametrize("name,reason", [("header.csv", "empty"), ("missing.csv", "io")])
def test_a_chart_without_rows_keeps_the_loader_s_refusal(tmp_path, monkeypatch, name, reason):
    (tmp_path / "header.csv").write_text(bars.HEADER)
    status, failure, _, library = bars.invoke(
        monkeypatch, "--ohlcv", tmp_path / name, "--memory-plan", library=planned(bars.Library()))
    assert status == 1 and library.rows == []
    assert (failure["code"], failure["args"]) == ("chart_bars_unreadable", {"reason": reason})


def test_a_run_without_the_option_is_left_alone(tmp_path, monkeypatch):
    def forbidden(*args):
        raise AssertionError("the program was prepared for a memory plan")

    monkeypatch.setattr(run_json, "_load_late_parts", forbidden)
    library = planned(sinks.SinkLibrary())
    asked = sinks.invoke(tmp_path, monkeypatch, library=library)
    plain = sinks.invoke(tmp_path, monkeypatch)
    assert asked[0] == 0 and asked[:3] == plain[:3]
    assert library.strategy_memory_plan_v1.questions == []


@pytest.mark.parametrize("prefix", ["--mem", "--memory", "--memory-"])
def test_a_prefix_that_named_an_older_option_still_does(prefix):
    parser = argparse.ArgumentParser()
    parser.add_argument("--profile")
    args = run_json._parse_output_series_limit(parser, [prefix, "1000000", "--pro", "jailed"])
    assert (args.memory_limit, args.profile) == (1_000_000, "jailed")
    assert (args.memory_plan, args.process_memory_limit) == (False, None)


# --- the limit -------------------------------------------------------------------

def test_the_minimum_is_enough_and_leaves_the_report_as_it_is(tmp_path, monkeypatch, host):
    plain = run_of(tmp_path, monkeypatch)
    minimum = plan_of(tmp_path, monkeypatch)[0]["minimum_bytes"]
    limited = run_of(tmp_path, monkeypatch, "--process-memory-limit", str(minimum))
    assert limited[0] == 0 and limited[:3] == plain[:3]
    assert limited[3].stores == [SMALLEST]
    # Mapped files, the stack and the shared windows of the report files are not private.
    private = minimum - (20 + 8 + 6) * MIB - 64 * 1024
    assert host.changes == [(resource.RLIMIT_DATA, (private, NO_LIMIT)),
                            (resource.RLIMIT_DATA, (NO_LIMIT, NO_LIMIT))]


def test_a_start_with_two_more_mib_still_takes_the_number_of_the_plan(tmp_path, monkeypatch):
    def program_of(mib):
        monkeypatch.setattr(run_json, "_program_bytes", lambda: ((mib - 28) * MIB, 20 * MIB, 0))

    program_of(64)  # a whole number of steps: one byte more needs the next one
    minimum = plan_of(tmp_path, monkeypatch)[0]["minimum_bytes"]
    program_of(66)
    status, text, _, _ = run_of(tmp_path, monkeypatch, "--process-memory-limit", str(minimum))
    assert status == 0, text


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
    for part in (str(minimum - 1), f"program {PROGRAM}", f"bars {CHART * 48}", f"stores {SMALLEST}"):
        assert part in said
    assert library.stores == [] and host.changes == []


@pytest.mark.parametrize("own,stores", [
    (None, SMALLEST + 10_000_000), (1_000_000, 1_000_000), (20_000_000, SMALLEST + 10_000_000)],
    ids=["rest", "own limit is smaller", "own limit is larger"])
def test_the_stores_get_the_rest_but_not_more_than_their_own_limit(tmp_path, monkeypatch, own, stores):
    minimum = plan_of(tmp_path, monkeypatch)[0]["minimum_bytes"]
    extra = () if own is None else ("--memory-limit", str(own))
    status, text, _, library = run_of(
        tmp_path, monkeypatch, "--process-memory-limit", str(minimum + 10_000_000), *extra)
    assert status == 0, text
    assert library.stores[-1] == stores


def test_a_larger_second_answer_takes_from_the_stores(tmp_path, monkeypatch):
    minimum = plan_of(tmp_path, monkeypatch)[0]["minimum_bytes"]
    library = with_stores(planned(sinks.SinkLibrary(), {}, {"fixed_bytes": 2_000_000}))
    status, text, _, _ = run_of(tmp_path, monkeypatch, "--process-memory-limit",
                                str(minimum + 10_000_000), library=library)
    assert status == 0, text
    first = SMALLEST + 10_000_000
    assert library.stores == [first, first - 1_000_000 - 20_000]  # and 2 % for the allocator


def test_a_second_answer_above_the_limit_is_refused_and_nothing_runs(tmp_path, monkeypatch):
    minimum = plan_of(tmp_path, monkeypatch)[0]["minimum_bytes"]
    library = with_stores(planned(sinks.SinkLibrary(), {}, {"fixed_bytes": 2_000_000}))
    status, text, _, _ = run_of(
        tmp_path, monkeypatch, "--process-memory-limit", str(minimum), library=library)
    refusal(status, text, 1, "setting_rejected", {
        "input": "process_memory_limit", "reason": "value_below_minimum",
        "minimum_bytes": str(minimum + 1_020_000)})
    assert library.rows == [] and library.installed == []
    assert library.calls.count("strategy_create") == library.calls.count("strategy_free") == 2


@pytest.mark.parametrize("room,stores", [(10_000_000, SMALLEST + 10_000_000), (-1, SMALLEST)],
                         ids=["enough", "too small"])
def test_a_plan_shows_what_a_limit_leaves_and_never_refuses(tmp_path, monkeypatch, host, room, stores):
    minimum = plan_of(tmp_path, monkeypatch)[0]["minimum_bytes"]
    plan, _ = plan_of(tmp_path, monkeypatch, "--process-memory-limit", str(minimum + room),
                      library=with_stores(planned(sinks.SinkLibrary())))
    assert list(plan) == KEYS[:-1] + ["process_memory_limit", "open"]
    assert (plan["process_memory_limit"], plan["minimum_bytes"]) == (minimum + room, minimum)
    assert plan["stores"] == stores
    assert plan["total_bytes"] == sum(plan[name] for name in PARTS) + stores
    assert host.changes == []


def test_a_lower_limit_of_the_host_stays(tmp_path, monkeypatch, host):
    host.now = {resource.RLIMIT_DATA: (50 * MIB, 60 * MIB), resource.RLIMIT_STACK: (NO_LIMIT, NO_LIMIT)}
    status, text, _, _ = run_of(tmp_path, monkeypatch, "--process-memory-limit", str(1 << 40))
    assert status == 0, text
    assert host.changes == [(resource.RLIMIT_STACK, (8 * MIB, NO_LIMIT)),
                            (resource.RLIMIT_STACK, (NO_LIMIT, NO_LIMIT))]


def test_the_closed_profile_s_area_is_not_private_memory(tmp_path, monkeypatch, host):
    monkeypatch.setenv("PF_SCRATCH_ARENA_BYTES", str(128 * MIB))
    library = with_stores(planned(jailed.ProfileLibrary()))
    status, text, stderr = jailed.invoke(
        tmp_path, monkeypatch, library, "--profile", "jailed", "--process-memory-limit", str(1 << 30))
    assert (status, stderr) == (0, ""), text
    assert host.changes[0] == (resource.RLIMIT_DATA, ((1 << 30) - (20 + 8 + 128) * MIB, NO_LIMIT))


def test_every_state_of_a_benchmark_gets_the_share(tmp_path, monkeypatch):
    status, text, _, library = run_of(tmp_path, monkeypatch, "--process-memory-limit", str(1 << 30),
                                      "--bench", "--warmup", "1", "--repeats", "2")
    assert status == 0, text
    assert len(library.stores) == 1 + 2 + 1 and len(set(library.stores)) == 1


def test_a_selected_range_is_limited_and_a_validation_is_not(tmp_path, monkeypatch, host):
    selected_library(monkeypatch)
    harness = reports.Harness(tmp_path)
    monkeypatch.setenv(LIMIT_ENV, "1")
    refused = harness.run("selected", phase_fd=False)
    assert json.loads(refused.stdout)["code"] == "setting_rejected"
    checked = harness.run("selected", phase_fd=False, extra=["--validate-window-only"])
    assert checked.status == 0 and json.loads(checked.stdout)["validation_only"] is True
    assert "native.start" not in refused.events and host.changes == []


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
    assert reserves == [None]
    assert library.calls.count("strategy_create") == library.calls.count("strategy_free") == 2


def test_an_engine_without_memory_names_the_limit_and_the_parts(tmp_path, monkeypatch, reserves):
    library = with_stores(planned(
        jailed.ProfileLibrary(fail_run=("out_of_memory", {})), {"open_places": 1}))
    status, text, stderr = jailed.invoke(
        tmp_path, monkeypatch, library, "--process-memory-limit", str(1 << 30))
    said = refusal(status, text, 1, "out_of_memory", {})
    assert str(1 << 30) in said and "without an upper number: engine" in said
    assert (stderr, reserves) == ("", [None])
    assert library.released == library.created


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
    bars.csv_file(tmp_path, "own.csv", count=3)
    bars.csv_file(tmp_path, "hour.csv", count=2)
    bars.binary_file(tmp_path, feed=True, name="minute.bin")  # two rows
    index = tmp_path / "symbols.json"
    index.write_text(json.dumps({
        "symbols": {"X:A": {"feeds": {"60": "hour.csv", "1": "minute.bin"}},
                    "X:B": {"feeds": {"60": "hour.csv"}}},
        "own_feeds": {"1": "own.csv"}}))
    args = argparse.Namespace(ohlcv=chart, ohlcv_bin=None, aux_security_feed=aux,
                              symbol_feeds=index)
    with run_json._ProcessMemory() as memory:
        memory.count_files(args)
    assert memory.chart_rows == 5
    # A close time beside each row of a feed; the engine copies the chart symbol's own rows.
    assert memory.bars == 5 * 48 + (2 + 2 + 2) * 56 + 4 * (48 + 48) + 3 * (56 + 48)
    assert memory.copied == (4 + 3) * 48
    assert memory.reading == run_json._reading_bytes("chart", chart.stat().st_size, 5)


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
    assert run_json._bar_file_rows(path, False) == (len(text), 2)
    assert run_json.load_bars(path)[1] == 2


def test_binary_rows_come_from_the_file_size(tmp_path):
    path, _ = bars.binary_file(tmp_path)
    assert run_json._bar_file_rows(path, True) == (2 * 48, 2)


def test_the_program_counts_private_and_file_maps_but_no_shared_window(tmp_path, monkeypatch):
    monkeypatch.undo()
    path = tmp_path / "library"
    path.write_bytes(bytes(16 * MIB))
    before = run_json._program_bytes()
    with path.open("rb") as file, \
            mmap.mmap(-1, 16 * MIB, flags=mmap.MAP_PRIVATE | mmap.MAP_ANONYMOUS), \
            mmap.mmap(-1, 16 * MIB), \
            mmap.mmap(file.fileno(), 16 * MIB, access=mmap.ACCESS_READ):
        after = run_json._program_bytes()
    for grown in (after[0] - before[0], after[1] - before[1]):
        assert 16 * MIB <= grown < 20 * MIB


def test_the_c_layout_matches_the_header():
    assert ctypes.sizeof(run_json.MemoryPlanInputC) == 72
    assert run_json.MemoryPlanInputC.bar_magnifier.offset == 32
    assert ctypes.sizeof(run_json.MemoryPlanC) == 128
    assert run_json.MemoryPlanC.open_places.offset == 72
    assert run_json.MemoryPlanC.list_bytes.offset == 80
