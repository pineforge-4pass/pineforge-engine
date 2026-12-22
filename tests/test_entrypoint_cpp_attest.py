"""The container entrypoint must not compile a mounted /in/strategy.cpp unless the host vouches for it.

The entrypoint compiles `/in/strategy.cpp` unchanged when no `/in/strategy.pine` is mounted. A caller that
can choose those bytes therefore chooses native code that runs in the engine's process. The host vouches
for exact bytes by exporting their sha256 as PINEFORGE_STRATEGY_CPP_SHA256 (environment is container
configuration; the user only controls the mounted bytes). Without a matching digest the entrypoint
refuses before g++ runs: exit 2 and one stdout line {"engine":"pineforge","error":...,"code":
"run_request_invalid","args":{"option":"generated_cpp"}}. PINEFORGE_ALLOW_UNATTESTED_CPP=1 is the
documented local-only opt-out. The .pine route is not touched.

The compiler records each call before compiling the strategy for the real runner.
"""
import errno
import hashlib
import json
import os
import shlex
import stat
import subprocess
from pathlib import Path

import pytest

TESTS = Path(__file__).resolve().parent
ENTRYPOINT = TESTS.parent / "docker" / "entrypoint.sh"
CPP_BYTES = (TESTS / "replay_strategy.cpp").read_bytes()


class Box:
    def __init__(self, root):
        self.root = root
        self.indir = root / "in"
        self.prefix = root / "prefix"
        self.bin = root / "bin"
        self.packages = root / "packages"
        self.called = root / "gxx-called"
        for d in (self.indir, self.prefix / "bin", self.prefix / "lib", self.bin):
            d.mkdir(parents=True)
        (self.prefix / "bin" / "pineforge-run").symlink_to(
            Path(os.environ["PINEFORGE_ATTEST_RUNNER"]).resolve(strict=True))
        (self.prefix / "lib" / "libpineforge.a").symlink_to(
            Path(os.environ["PINEFORGE_ATTEST_ARCHIVE"]).resolve(strict=True))
        (self.prefix / "include").symlink_to(TESTS.parent / "include")
        package = self.packages / "pineforge_codegen"
        package.mkdir(parents=True)
        (package / "__init__.py").touch()
        (package / "cpp_allowlist.py").write_text(
            "def check_generated_cpp(text):\n"
            f"    return [] if text == {CPP_BYTES.decode()!r} else [object()]\n",
            encoding="utf-8")
        # The snapshot needs the strategy's local header and the generated version header.
        compiler = shlex.join([os.environ["PINEFORGE_ATTEST_CXX"], "-I", str(TESTS),
                               "-I", os.environ["PINEFORGE_ATTEST_INCLUDE"]])
        gxx = self.bin / "g++"
        gxx.write_text(
            '#!/usr/bin/env bash\n'
            f': > {shlex.quote(str(self.called))}\n'
            f'printf "%s\\0" "$@" >> {shlex.quote(str(self.called))}\n'
            f'exec {compiler} "$@"\n', encoding="utf-8")
        gxx.chmod(gxx.stat().st_mode | stat.S_IXUSR)
        (self.indir / "ohlcv.csv").write_text(
            "timestamp,open,high,low,close,volume\n1704067200000,100,100,100,100,10\n", encoding="utf-8")

    def put_cpp(self):
        (self.indir / "strategy.cpp").write_bytes(CPP_BYTES)

    def run(self, extra=None):
        env = {k: v for k, v in os.environ.items()
               if not k.startswith("PINEFORGE_")}
        env.update({"PATH": f"{self.bin}:{os.environ['PATH']}", "PINEFORGE_PREFIX": str(self.prefix),
                    "PINEFORGE_IN_DIR": str(self.indir), "TMPDIR": str(self.root),
                    "PYTHONPATH": str(self.packages), "PYTHONDONTWRITEBYTECODE": "1"})
        env.update(extra or {})
        return subprocess.run(["bash", str(ENTRYPOINT)], env=env, stdin=subprocess.DEVNULL,
                              capture_output=True, encoding="utf-8", errors="replace", check=False)


@pytest.fixture
def box(tmp_path):
    return Box(tmp_path)


def assert_typed_refusal(result, box):
    assert result.returncode == 2, (result.returncode, result.stderr)
    lines = result.stdout.splitlines()
    assert len(lines) == 1, result.stdout
    document = json.loads(lines[0])
    assert document["engine"] == "pineforge"
    assert document["code"] == "run_request_invalid"
    assert document["args"] == {"option": "generated_cpp"}
    assert isinstance(document["error"], str) and "strategy.cpp" in document["error"]
    assert not box.called.exists(), "g++ ran on bytes nobody vouched for"


def test_plain_cpp_without_a_digest_is_refused_before_g_plus_plus(box):
    box.put_cpp()
    assert_typed_refusal(box.run(), box)


def test_cpp_with_a_wrong_digest_is_refused(box):
    box.put_cpp()
    wrong = hashlib.sha256(CPP_BYTES + b"x").hexdigest()
    assert_typed_refusal(box.run({"PINEFORGE_STRATEGY_CPP_SHA256": wrong}), box)


def test_cpp_with_a_malformed_digest_is_refused(box):
    box.put_cpp()
    assert_typed_refusal(box.run({"PINEFORGE_STRATEGY_CPP_SHA256": "not-a-digest"}), box)


def assert_run_report(stdout):
    document = json.loads(stdout)
    assert document["engine"] == "pineforge"
    assert "error" not in document


def test_cpp_with_the_matching_digest_compiles_and_runs(box):
    box.put_cpp()
    digest = hashlib.sha256(CPP_BYTES).hexdigest()
    result = box.run({"PINEFORGE_STRATEGY_CPP_SHA256": digest})
    assert result.returncode == 0, result.stderr
    assert_run_report(result.stdout)
    assert box.called.exists()


@pytest.mark.parametrize("dirname", ["work\\dir", "work\ndir"], ids=["backslash", "newline"])
def test_cpp_attestation_is_independent_of_snapshot_path(box, dirname):
    box.put_cpp()
    scratch = box.root / dirname
    scratch.mkdir()
    result = box.run({"TMPDIR": str(scratch),
                      "PINEFORGE_STRATEGY_CPP_SHA256": hashlib.sha256(CPP_BYTES).hexdigest()})
    assert result.returncode == 0, (result.stdout, result.stderr)
    assert_run_report(result.stdout)
    assert box.called.exists()
    args = box.called.read_bytes().split(b"\0")
    snapshots = [Path(os.fsdecode(arg)) for arg in args if arg.endswith(b"/strategy.cpp")]
    assert len(snapshots) == 1, args
    assert snapshots[0].parent.parent == scratch


def test_unreadable_chart_reports_the_os_error_on_stderr(box):
    box.put_cpp()
    chart = box.indir / "ohlcv.csv"
    mode = chart.stat().st_mode
    chart.chmod(0)
    try:
        assert not os.access(chart, os.R_OK), (
            f"NOT COMPARED: expected unreadable chart, actually readable by uid {os.geteuid()}")
        result = box.run({"PINEFORGE_STRATEGY_CPP_SHA256": hashlib.sha256(CPP_BYTES).hexdigest()})
    finally:
        chart.chmod(mode)
    assert result.returncode == 4, (result.stdout, result.stderr)
    message = f"--ohlcv: {chart}: {os.strerror(errno.EACCES)}"
    assert json.loads(result.stdout) == {"engine": "pineforge", "error": message,
                                         "code": "chart_bars_unreadable", "args": {"reason": "io"}}
    assert message in result.stderr


def test_unreadable_auxiliary_feed_reports_the_feed_path(box):
    box.put_cpp()
    feed = box.indir / "other.csv"
    feed.write_bytes((box.indir / "ohlcv.csv").read_bytes())
    index = box.indir / "symbols.json"
    symbols = {"OTHER": {"feeds": {"1": feed.name}}}
    index.write_text(json.dumps({"symbols": symbols}), encoding="utf-8")
    mode = feed.stat().st_mode
    feed.chmod(0)
    try:
        assert not os.access(feed, os.R_OK), (
            f"NOT COMPARED: expected unreadable feed, actually readable by uid {os.geteuid()}")
        result = box.run({"PINEFORGE_STRATEGY_CPP_SHA256": hashlib.sha256(CPP_BYTES).hexdigest(),
                          "PINEFORGE_SYMBOL_FEEDS": str(index)})
    finally:
        feed.chmod(mode)
    assert result.returncode == 4, result.stdout
    document = json.loads(result.stdout)
    assert document["code"] == "symbol_feeds_refused"
    assert document["args"] == {"reason": "feed_unreadable"}
    assert isinstance(document["error"], str) and str(feed) in document["error"]


def test_a_changed_byte_after_the_host_hashed_it_is_refused(box):
    box.put_cpp()
    digest = hashlib.sha256(CPP_BYTES).hexdigest()
    (box.indir / "strategy.cpp").write_bytes(CPP_BYTES + b"// appended by the user\n")
    assert_typed_refusal(box.run({"PINEFORGE_STRATEGY_CPP_SHA256": digest}), box)


def test_local_dev_opt_out_compiles_without_a_digest(box):
    box.put_cpp()
    result = box.run({"PINEFORGE_ALLOW_UNATTESTED_CPP": "1"})
    assert result.returncode == 0, result.stderr
    assert box.called.exists()


def test_the_opt_out_flag_needs_the_exact_value(box):
    box.put_cpp()
    assert_typed_refusal(box.run({"PINEFORGE_ALLOW_UNATTESTED_CPP": "yes"}), box)
