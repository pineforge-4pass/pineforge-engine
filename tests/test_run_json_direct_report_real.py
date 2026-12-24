# SPDX-License-Identifier: Apache-2.0
"""The jailed JSON program with a real module: its memory, and a reader that leaves.

The peak counts the program's own pages. The pages of the area on descriptor 5
are left out: they hold the run's rows, and the host sets their size.

The time is compared by hand with the program of another checkout:
    PINEFORGE_REPORT_ROWS_SO=MODULE python3 tests/test_run_json_direct_report_real.py \\
        --against OTHER_CHECKOUT/docker/run_json.py
"""
from __future__ import annotations

import os
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
RUNNER = ROOT / "docker" / "run_json.py"


def exec_jailed(arena, runner, *arguments):
    """Put the area on descriptor 5 and become the program, on one processor."""
    import resource
    import signal

    os.dup2(int(arena), 5, inheritable=True)
    os.close(int(arena))
    # Linux counts pages per processor and adds them up late; one keeps the lag small.
    os.sched_setaffinity(0, {max(os.sched_getaffinity(0))})
    signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
    resource.setrlimit(resource.RLIMIT_FSIZE, (0, 0))
    os.execv(sys.executable, [sys.executable, "-B", runner, *arguments])


if __name__ == "__main__" and sys.argv[1:2] == ["--exec-jailed"]:
    exec_jailed(*sys.argv[2:])


from dataclasses import dataclass
import json
import re
import selectors
import statistics
import subprocess
import tempfile
import time

from test_run_json_metrics_only_real import write_tape
from test_run_json_sink_fd import sealed_arena_fd

MIB = 1024 * 1024
ARENA_BYTES = 128 * MIB
# The smallest total docs/pages/memory-management.md names. Without a total the
# engine's own caches fill with the trades, up to their fixed sizes.
# expectation corrected: 437,888 -> 437,664, because the numbers of requests need no store any more.
SMALLEST_LIMIT = 437_664
ELAPSED = re.compile(rb'"elapsed_seconds":[0-9.]+')


@dataclass
class Run:
    text: bytes
    trades: int
    anonymous: int
    files: int
    seconds: float

    @property
    def peak(self):
        return self.anonymous + self.files

    def __str__(self):
        return (f"{self.trades} trades: peak={self.peak} anonymous={self.anonymous} "
                f"files={self.files}")


def launch(tape, hold, *, runner=RUNNER, limit=SMALLEST_LIMIT):
    environment = {key: value for key, value in os.environ.items()
                   if not key.startswith(("PINEFORGE_", "PF_"))}
    environment.update(PF_SCRATCH_ARENA_FD="5", PF_SCRATCH_ARENA_BYTES=str(ARENA_BYTES))
    arena = sealed_arena_fd(ARENA_BYTES)
    try:
        return subprocess.Popen(
            [sys.executable, "-B", str(Path(__file__).resolve()), "--exec-jailed", str(arena),
             str(runner), "--so", os.environ["PINEFORGE_REPORT_ROWS_SO"],
             "--ohlcv-bin", str(tape), "--input-tf", "1", "--script-tf", "1",
             "--profile", "jailed", "--inputs", json.dumps({"hold": str(hold)}),
             *(["--memory-limit", str(limit)] if limit is not None else [])],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env=environment, pass_fds=(arena,))
    finally:
        os.close(arena)


def own_memory(pid):
    """Resident anonymous pages and file pages, without shared memory; none once it has ended."""
    try:
        status = Path(f"/proc/{pid}/status").read_text(encoding="ascii")
    except (FileNotFoundError, ProcessLookupError):
        return 0, 0
    pages = dict(re.findall(r"^Rss(Anon|File):\s+(\d+) kB$", status, re.M))
    return tuple(1024 * int(pages.get(kind, 0)) for kind in ("Anon", "File"))


def run(tape, hold, *, watch=True, **options):
    started, highest, chunks = time.perf_counter(), (0, 0), []
    with launch(tape, hold, **options) as process, selectors.DefaultSelector() as selector:
        selector.register(process.stdout, selectors.EVENT_READ)
        while True:
            if watch:
                highest = max(highest, own_memory(process.pid), key=sum)
            if selector.select(.001 if watch else None):
                chunk = os.read(process.stdout.fileno(), MIB)
                if not chunk:
                    break
                chunks.append(chunk)
        errors = process.stderr.read()
    seconds, text = time.perf_counter() - started, b"".join(chunks)
    assert (process.returncode, errors) == (0, b""), (text[-2000:], errors[-2000:])
    # The parts before the rows; the rows themselves are only counted.
    head = json.loads(text[:text.index(b',"trades":[')] + b"}")
    assert text.count(b'"open_profit":') >= head["input"]["bars"]
    result = Run(text, head["summary"]["total_trades"], *highest, seconds)
    print(f"bars={head['input']['bars']} {result} text={len(text)} "
          f"area={head['diagnostics']['scratch_arena_high_water_bytes']} seconds={seconds:.2f}",
          flush=True)
    return result


def middle(runs):
    """The run with the middle peak of three."""
    return sorted(runs, key=lambda result: result.peak)[len(runs) // 2]


def highest(runs):
    """The run with the highest peak."""
    return max(runs, key=lambda result: result.peak)


def test_memory_does_not_grow_with_the_closed_trades(tmp_path):
    tape = write_tape(tmp_path / "bars.bin", 200_000)
    run(tape, 2000)  # only brings the program's files into the page cache
    few, more = ([run(tape, hold) for _ in range(3)] for hold in (2000, 20))
    assert 90 <= few[0].trades <= 100 and 9_900 <= more[0].trades <= 10_000, (few[0], more[0])
    # expectation corrected: 1 MiB above the middle run with few trades -> 2 MiB above the highest
    # one, because few trades never fill a batch of rows. A full batch, 512 rows as single texts, as
    # one text and in its pieces, takes 0.6 to 1.3 MB on four builds, older ones included, and runs
    # of one kind lie up to 0.9 MB apart. Less memory with more trades is no fault.
    allowed = highest(few).peak + 2 * MIB
    assert middle(more).peak <= allowed, f"{middle(more)}, allowed {allowed}; {highest(few)}"
    # From here on the batch is always full, and nothing may grow with the trades.
    # expectation corrected: 1 MiB above the highest run with 9,999 trades -> above the highest run
    # of both shorter kinds. A run with 99 trades can take more than one with 9,999: 128.5 and 128.8
    # million bytes against 127.6 and 127.9, and 128.8 and 129.2 with 199,998 trades.
    # A run with this many trades takes ten minutes. Only one that lies above gets two more.
    shorter = highest(few + more)
    allowed = shorter.peak + MIB
    most = [run(tape, 1)]
    assert most[0].trades >= 199_000, most[0].trades
    if most[0].peak > allowed:
        most += [run(tape, 1), run(tape, 1)]
    assert middle(most).peak <= allowed, f"{middle(most)}, allowed {allowed}; {shorter}"


def test_memory_grows_with_the_bars_by_the_bars_and_the_two_curves_alone(tmp_path):
    counts = (100_000, 1_000_000)
    small, large = (run(write_tape(tmp_path / f"{bars}.bin", bars), bars // 100)
                    for bars in counts)
    assert small.trades == large.trades >= 90
    # 48 bytes a bar, and 24 a point in the engine's curve and in the report's.
    allowed = (counts[1] - counts[0]) * (48 + 24 + 24) + MIB
    assert large.peak - small.peak <= allowed, (small.peak, large.peak, allowed)


def test_a_reader_that_leaves_after_the_first_piece_ends_the_program_with_status_one(tmp_path):
    tape = write_tape(tmp_path / "bars.bin", 100_000)
    whole = run(tape, 1000)
    with launch(tape, 1000) as process:
        first = process.stdout.read(MIB)
        process.stdout.close()
        errors = process.stderr.read()
    assert process.returncode == 1
    assert errors == b"run_json: the report could not be written: [Errno 32] Broken pipe\n"
    assert len(first) == MIB and len(whole.text) > 4 * MIB
    assert ELAPSED.sub(b"", whole.text).startswith(ELAPSED.sub(b"", first))


def against(other):
    """Five runs of each program in turn: the same text, and at most 3 % more time."""
    seconds, texts = {str(other): [], str(RUNNER): []}, set()
    with tempfile.TemporaryDirectory() as directory:
        tape = write_tape(Path(directory) / "bars.bin", 1_000_000)
        for _ in range(5):
            for runner, samples in seconds.items():
                result = run(tape, 10_000, runner=runner, limit=None, watch=False)
                samples.append(result.seconds)
                texts.add(ELAPSED.sub(b"", result.text))
    before, after = map(statistics.median, seconds.values())
    print(f"other={before:.3f}s this={after:.3f}s ratio={after / before:.4f} "
          f"same_text={len(texts) == 1}")
    return 0 if len(texts) == 1 and after <= before * 1.03 else 1


if __name__ == "__main__":
    if sys.argv[1:2] != ["--against"] or len(sys.argv) != 3:
        raise SystemExit("expected --against OTHER_CHECKOUT/docker/run_json.py")
    raise SystemExit(against(Path(sys.argv[2]).resolve()))
