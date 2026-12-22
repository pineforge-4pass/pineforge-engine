"""A jailed array report goes to stdout while it is serialized; its text is not kept.

The native calls, the planner and the clock are the doubles of the neighbouring
tests. Report assembly, the proof before the first byte, publication and cleanup
are real. Each report with rows is longer than two pieces of 1 MiB, so a byte that
is sent too early is seen.
"""
import ctypes
import io
import itertools
import json
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
import sys
import tracemalloc
from unittest import mock

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "docker"))
sys.path.insert(0, str(ROOT / "tests"))

import run_json
import run_json_bounded_transport_test as transport
import run_json_stringio_test as buffered
import test_run_json_jailed_profile as profiles
import test_run_json_nonfinite_report as reports
import test_run_json_sink_fd as fd_sinks

_MIB = 1024 * 1024
JAILED = ("--profile", "jailed")
MANY = (1.0,) * 8000  # about 2.5 MiB of trade rows
OBSERVER = "strategy_set_execution_observer_v1"
WINDOW = "strategy_set_selected_window_v1"


class RowsLibrary(profiles.ScratchRecorder, fd_sinks.bars.Library):
    """A native run that ends with `count` trades and twice as many points."""

    def __init__(self, count, *, outputs=False, after_run=lambda: None):
        super().__init__()
        self.init_scratch()
        self.strategy_create = self.export("strategy_create", self.create)
        self.strategy_free = self.export("strategy_free", self.release)
        self.result, *self.arrays = transport.population(count)
        self.after_run = after_run
        if outputs:
            transport.install_output_fixture(self, 2 * count)

    def run(self, state, feed, count, *args):
        assert count == self.result.equity_curve_len
        ctypes.memmove(ctypes.addressof(args[-1]._obj),
                       ctypes.addressof(self.result), ctypes.sizeof(self.result))
        self.after_run()


class OrderedLibrary(profiles.SelectedProfileLibrary):
    """Put the calls that end a run into the harness's own list of events."""

    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        for name in (OBSERVER, WINDOW, "report_free", "strategy_free"):
            setattr(self, name, self.noted(name, getattr(self, name)))

    def noted(self, name, call):
        def note(*args):
            self.events.append(name)
            return call(*args)
        return note


class ClosedReader(reports.selected.Stdout):
    """The reader takes one piece and closes the pipe."""

    def write(self, text):
        if self.parts:
            self.events.append("stdout.closed")
            raise BrokenPipeError(32, "Broken pipe")
        return super().write(text)


@pytest.fixture
def harness(tmp_path, monkeypatch):
    monkeypatch.setattr(reports, "ReportLib", OrderedLibrary)
    return reports.Harness(tmp_path)


def publish(tmp_path, library, stdout, *, outputs=False):
    source = fd_sinks.bars.csv_file(tmp_path, count=library.result.equity_curve_len)
    errors = io.StringIO()
    with mock.patch.object(run_json, "load_strategy", lambda path: library), \
            mock.patch.object(run_json.time, "time", lambda: 10.), \
            redirect_stdout(stdout), redirect_stderr(errors):
        status = run_json.main(["--so", "unused.so", "--ohlcv", str(source), *JAILED,
                                *(["--outputs"] if outputs else [])])
    return status, errors.getvalue()


def ending(result):
    """The events from the start of serialization, a repeated one named once."""
    tail = result.events[result.events.index("advance:serialization"):]
    return [name for name, _ in itertools.groupby(tail)]


def let_go(mode):
    return ["advance:serialization", OBSERVER, *([WINDOW] if mode == "selected" else [])]


@pytest.mark.parametrize("outputs", [False, True], ids=["plain", "recorded-outputs"])
def test_peak_from_the_result_to_the_last_byte_does_not_grow_with_the_rows(tmp_path, outputs):
    # Tracing starts when the native result exists and ends after publication.
    # The bound is one piece; the longer report alone has over 4 MiB more text.
    peaks, sizes = [], []
    for count in (6000, 18000):
        library = RowsLibrary(count, outputs=outputs, after_run=tracemalloc.start)
        stdout = buffered._CountingStdout()
        try:
            result = publish(tmp_path, library, stdout, outputs=outputs)
            peaks.append(tracemalloc.get_traced_memory()[1])
        finally:
            tracemalloc.stop()
        assert result == (0, "")
        assert library.released == library.created and stdout.largest == _MIB
        sizes.append(stdout.size)
    assert sizes[0] > 2 * _MIB and sizes[1] - sizes[0] > 4 * _MIB, sizes
    assert peaks[1] - peaks[0] <= _MIB, (peaks, sizes)


@pytest.mark.parametrize("route,rows", [
    ("recorded-outputs", 6000), ("selected", len(MANY)), ("no-trades", 0)])
def test_text_is_the_one_the_old_buffer_held(tmp_path, monkeypatch, harness, route, rows):
    # The rows that the proof leaves out must all be in the published text.
    def text():
        if route == "recorded-outputs":
            stdout = io.StringIO()
            status, errors = publish(
                tmp_path, RowsLibrary(3000, outputs=True), stdout, outputs=True)
            return status, stdout.getvalue(), errors
        result = harness.run("selected" if route == "selected" else "ordinary",
                             extra=JAILED, pnls=(1.0,) * rows)
        return result.status, result.stdout, result.stderr

    direct = text()
    monkeypatch.setattr(run_json, "_prepare_report_json", buffered._old_prepare_report_json)
    assert text() == direct
    assert direct[0] == 0 and direct[2] == ""
    document = json.loads(direct[1])
    written = (document["outputs"]["events"] if route == "recorded-outputs"
               else document["trades"])
    assert len(written) == rows and document["equity_curve"]
    assert (len(direct[1]) > 2 * _MIB) == (rows > 0)


@pytest.mark.parametrize("mode", reports.MODES)
def test_a_bad_value_behind_the_rows_is_refused_before_the_first_byte(harness, mode):
    result = harness.run(mode, extra=JAILED, pnls=MANY,
                         inject=lambda document: document.update(late=float("inf")))
    reports.assert_failure(result, reports.POST_EXECUTION_FAILED,
                           {"phase": "serialization", "reason": "exception"},
                           serialization=True, mode=mode)
    # The run is freed before its one failure line, as on every refusal.
    assert ending(result) == [
        *let_go(mode), "report_free", "strategy_free", "stdout.write", "stdout.flush"]


@pytest.mark.parametrize("mode", reports.MODES)
def test_the_run_is_let_go_before_the_first_byte_and_freed_after_the_last(harness, mode):
    result = harness.run(mode, extra=JAILED, pnls=MANY)
    assert (result.status, result.stderr) == (0, "")
    assert result.events.count("stdout.write") > 2
    assert result.events.count("report_free") == result.events.count("strategy_free") == 1
    assert ending(result) == [
        *let_go(mode), "stdout.write", "report_free", "strategy_free",
        "stdout.flush", "advance:completed"]


@pytest.mark.parametrize("mode", reports.MODES)
def test_a_reader_that_closes_after_the_first_piece(harness, monkeypatch, mode):
    whole = harness.run(mode, extra=JAILED, pnls=MANY)
    monkeypatch.setattr(reports.selected, "Stdout", ClosedReader)
    result = harness.run(mode, extra=JAILED, pnls=MANY)
    assert whole.status == 0 and result.status == 1
    assert result.stdout == whole.stdout[:_MIB]
    assert result.stderr == (
        "run_json: report_post_execution_failed (phase serialization, reason io): "
        "the report could not be written whole: [Errno 32] Broken pipe\n")
    # Nothing is written after the fault, and the phase stays where it was.
    assert ending(result) == [
        *let_go(mode), "stdout.write", "stdout.closed", "report_free", "strategy_free"]
    assert result.records[-1]["phase"] == "serialization"
