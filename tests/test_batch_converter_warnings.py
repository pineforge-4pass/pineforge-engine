# SPDX-License-Identifier: Apache-2.0
"""What the converter warns of in a script reaches the screen of the container and the report.

usage: test_batch_converter_warnings.py CASE pineforge-run STRATEGY PLANNER
"""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from test_batch_aux_security import HEADER, MINUTE, START, bar
from test_compile_inventory_pipeline import ENTRYPOINT, ROOT, RUNNER_LOG, Box, run_entrypoint

HEAD = '//@version=6\nstrategy("warnings")\n'  # so each script below begins in line 3
CPP = "// the C++ of the script\n"
# A stand-in for the converter, with the words of the real one. It warns of these names in a script, and
# lists kind by kind what it finds, as the real one does, not in the order of the script.
KINDS = [
    (r"\bbar_index\b", "PF-W1067", "bar_index diverges from TradingView semantics in PineForge.",
     "bar_index depends on the data window; PineForge and TradingView produce different values for the same script."),
    (r"\b(plot|alert)\(", "PF-W1508", "{0}(...) has no effect in PineForge backtests (visual only).", None),
    (r"\bsyminfo\.(root|field_\d+)\b", "PF-W1520",
     'syminfo.{0} is na unless the run declares a value for "{0}" in its symbol metadata.', None),
    (r"\bsyminfo\.ticker\b", "PF-W2020",
     "This request names the ticker without its exchange. TradingView may take another exchange's market for it; "
     "PineForge reads the chart's own bars.", "Use syminfo.tickerid."),
]
CONVERTER = f"KINDS = {KINDS!r}\nCPP = {CPP!r}\n" + r"""
import hashlib
import os
import re
from types import SimpleNamespace

MODE = os.environ.get("TEST_CONVERTER")


def found(source, filename):
    # A library that the script imports reads bar_index in its second line.
    places = [(name, 2, 9, KINDS[0], ()) for name in re.findall(r"^import (\S+)", source, re.M)]
    for kind in KINDS:
        for match in re.finditer(kind[0], source):
            before = source[:match.start()]
            places.append((filename, before.count("\n") + 1, len(before) - before.rfind("\n"), kind, match.groups()))
    return [SimpleNamespace(code=code, message=message.format(*names), hint=hint,
                            location=SimpleNamespace(file=file, line=line, col=column))
            for file, line, column, (_, code, message, hint), names in places]


def transpile(source, *, filename="<input>"):
    return CPP


def transpile_full(source, *, filename="<input>"):
    if MODE == "fails":
        raise ValueError("no list of the inputs")
    return {"cpp": CPP, "diagnostics": found(source, filename)}


def transpile_with_request_inventory(source, *, filename="<input>"):
    return {"cpp": CPP, "diagnostics": found(source, filename), "request_feed_inventory": {
        "schema": "pineforge-request-feed-inventory/v1", "source_sha256": hashlib.sha256(CPP.encode()).hexdigest(),
        "artifact_sha256": None, "primary_chart_timeframe": None, "entries": []}}


def diagnostics_catalog():
    return {"codes": {code: {} if MODE == "no field" else {"visual_only": code == "PF-W1508"}
                      for _, code, _, _ in KINDS}}


if MODE == "older":
    del transpile_full
"""
# The compiler stub emits a placeholder. The program runs the built module in its place.
PROGRAM = RUNNER_LOG + """
program = json.loads(os.environ["TEST_PROGRAM"])
argv[argv.index("--so") + 1] = os.environ["TEST_STRATEGY_SO"]
os.execv(program[0], [*program, *argv])
"""


def row(code, line, column, *names, **library):
    message, hint = next(kind[2:] for kind in KINDS if kind[1] == code)
    return {"code": code, "line": line, "column": column, "message": message.format(*names), "hint": hint, **library}


def warning(found, places=None):
    """The line on the screen for a row of the report."""
    places = places or f"{found['line']}:{found['column']}"
    words = " ".join(filter(None, (found["message"], found["hint"])))
    return f"[pineforge] warning {found['code']} at {found.get('library', 'strategy.pine')}:{places}: {words}"


def write_chart(path):
    path.write_text(HEADER + "".join(bar(START + i * MINUTE, 100 + i) for i in range(6)), encoding="utf-8")


def both_programs(runner, planner, work):
    """The second one lies as in the image, with the planner of a window in the folder beside it."""
    installed = work / "installed"
    shutil.copytree(ROOT / "docker", installed / "bin")
    (installed / "lib").mkdir()
    shutil.copyfile(planner, installed / "lib" / "libpineforge_window_plan.so")
    return [runner], [sys.executable, "-B", installed / "bin" / "run_json.py"]


class Container(Box):
    def __init__(self, root, program, module):
        super().__init__(root, runner_script=PROGRAM)
        (self.fakepkgs / "pineforge_codegen" / "__init__.py").write_text(CONVERTER, encoding="utf-8")
        write_chart(self.indir / "ohlcv.csv")
        self.settings = {"TEST_PROGRAM": json.dumps([str(part) for part in program]),
                         "TEST_STRATEGY_SO": str(module),
                         "PINEFORGE_INPUT_TF": "1", "PINEFORGE_SCRIPT_TF": "1"}

    def start(self, script, **settings):
        (self.indir / "strategy.pine").write_text(HEAD + script, encoding="utf-8")
        result = run_entrypoint(self, {**self.settings, **settings})
        assert result.returncode == 0, (result.returncode, result.stdout, result.stderr)
        return result

    def check(self, script, screen, rows, **settings):
        """A whole run: the lines of the conversion on the screen, and the list in the report."""
        result = self.start(script, **settings)
        converted, ran = result.stderr.split("[pineforge] compiling strategy.cpp ...\n")
        said = converted.split("[pineforge] transpiling strategy.pine ...\n")[1].splitlines()
        assert said == screen, "\n".join(said)
        assert "PF-W" not in ran, ran  # nobody says it twice
        report = json.loads(result.stdout)
        assert report["summary"]["total_trades"] == 1, report["summary"]
        # An empty list is left out, as that of the engine's warnings is.
        assert report["diagnostics"].get("converter_warnings", "none") == (rows or "none"), report["diagnostics"]


def scripts(runner, module, planner, work):
    """Each script by the screen and by the report, in both programs."""
    for at, program in enumerate(both_programs(runner, planner, work)):
        box = Container(work / str(at), program, module)
        box.check('held = syminfo.root == "ES"\n', [
            '[pineforge] warning PF-W1520 at strategy.pine:3:8: syminfo.root is na unless the run declares a value '
            'for "root" in its symbol metadata.'], [row("PF-W1520", 3, 8, "root")])
        box.check('day = request.security(syminfo.ticker, "D", close)\n', [
            "[pineforge] warning PF-W2020 at strategy.pine:3:24: This request names the ticker without its exchange. "
            "TradingView may take another exchange's market for it; PineForge reads the chart's own bars. "
            "Use syminfo.tickerid."], [row("PF-W2020", 3, 24)])
        # What only draws has one line together. The report has each of them.
        box.check('plot(close)\nalert("up")\nplot(open)\n', [
            "[pineforge] 3 calls that only draw or alert have no effect in a backtest: plot, alert"],
            [row("PF-W1508", 3, 1, "plot"), row("PF-W1508", 4, 1, "alert"), row("PF-W1508", 5, 1, "plot")])
        box.check("fast = ta.ema(close, 9)\n", [], [])
        box.check("plot(close)\n" * 100, [
            "[pineforge] 100 calls that only draw or alert have no effect in a backtest: plot"],
            [row("PF-W1508", 3 + i, 1, "plot") for i in range(100)])


def order(runner, module, planner, work):
    """The order of the script, not that of the converter. What is said in the same words has one line."""
    reads = [row("PF-W1067", *place) for place in ((4, 5), (4, 17), (6, 6), (7, 5), (8, 5))]
    root, library = row("PF-W1520", 5, 8, "root"), row("PF-W1067", 2, 9, library="made/Up/1")
    Container(work / "box", [runner], module).check(
        "import made/Up/1 as up\na = bar_index + bar_index\nheld = syminfo.root\n"
        "plot(bar_index)\nb = bar_index\nc = bar_index\n",
        ["[pineforge] 1 call that only draws or alerts has no effect in a backtest: plot",
         warning(reads[0], "4:5, 4:17, 6:6 and 2 more"), warning(root), warning(library)],
        [*reads[:2], root, row("PF-W1508", 6, 1, "plot"), *reads[2:], library])


def many(runner, module, planner, work):
    """A thousand warnings end no run. The screen has the first ones and says how many it leaves out."""
    rows = [row("PF-W1520", 3 + i, 8, f"field_{i}") for i in range(1000)]
    script = "".join(f"held = syminfo.field_{i}\n" for i in range(1000))
    box = Container(work / "box", [runner], module)
    box.check(script, [*map(warning, rows[:20]), "[pineforge] 980 more warnings not shown; the report has them all, "
                                                 "in diagnostics.converter_warnings"], rows)
    # Of the 4000 bytes that a host allows, the run has three quarters left.
    *shown, cut = box.start(script, PINEFORGE_TRANSPILE_ONLY="1",
                            PINEFORGE_DIAGNOSTIC_MAX_BYTES="4000").stderr.splitlines()
    assert shown and shown == [warning(found) for found in rows[:len(shown)]], shown
    assert sum(len(line) + 1 for line in shown) <= 1000, shown
    assert cut == f"[pineforge] {1000 - len(shown)} more warnings not shown", cut


def transpile_only(runner, module, planner, work):
    """The C++ alone on stdout, and the lines beside it. A closed screen changes no exit code."""
    box = Container(work / "box", [runner], module)
    result = box.start("held = syminfo.root\n", PINEFORGE_TRANSPILE_ONLY="1")
    assert result.stdout == CPP, result.stdout
    assert result.stderr.splitlines() == [warning(row("PF-W1520", 3, 8, "root"))], result.stderr
    reader, writer = os.pipe()
    os.close(reader)
    closed = subprocess.run(["bash", ENTRYPOINT], env=box.env({"PINEFORGE_TRANSPILE_ONLY": "1"}),
                            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=writer)
    os.close(writer)
    assert (closed.returncode, closed.stdout) == (0, CPP.encode()), closed


def build_only(runner, module, planner, work):
    """The lines come at the build. Nothing of them stays for a later run."""
    box, build = Container(work / "box", [runner], module), work / "build"
    build.mkdir()
    result = box.start("held = syminfo.root\n", PINEFORGE_BUILD_ONLY="1", PINEFORGE_WORK_DIR=str(build))
    assert warning(row("PF-W1520", 3, 8, "root")) in result.stderr.splitlines(), result.stderr
    assert sorted(path.name for path in build.iterdir()) == ["engine-step.json", "strategy.cpp", "strategy.so"]
    argv = json.loads((build / "engine-step.json").read_text(encoding="ascii"))["argv"]
    assert "--converter-warnings" not in argv, argv


def converters(runner, module, planner, work):
    """A converter that can't say all of it converts the script all the same."""
    script, rows = "held = syminfo.root\nplot(close)\n", [row("PF-W1520", 3, 8, "root"), row("PF-W1508", 4, 1, "plot")]
    box = Container(work / "box", [runner], module)
    box.check(script, [], [], TEST_CONVERTER="older")
    box.check(script, ["[pineforge] not all that the converter warns of could be listed: no list of the inputs"],
              [], TEST_CONVERTER="fails")
    box.check(script, [*map(warning, rows)], rows, TEST_CONVERTER="no field")


def window(runner, module, planner, work):
    """A run over a part of the chart converts the script with a list of its requests, in a step of its own."""
    root, plot = row("PF-W1520", 3, 8, "root"), row("PF-W1508", 4, 1, "plot")
    for at, program in enumerate(both_programs(runner, planner, work)):
        Container(work / str(at), program, module).check(
            "held = syminfo.root\nplot(close)\n",
            ["[pineforge] 1 call that only draws or alerts has no effect in a backtest: plot", warning(root)],
            [root, plot], PINEFORGE_REPORT_POLICY="selected-window/v1", PINEFORGE_PREROLL_BARS="0",
            PINEFORGE_FED_START_MS=str(START), PINEFORGE_WINDOW_START_MS=str(START),
            PINEFORGE_WINDOW_END_MS=str(START + 6 * MINUTE))


def files(runner, module, planner, work):
    """The option itself: a list goes into the report as it is, and a file with anything else ends no run."""
    chart, given = work / "chart.csv", work / "given.json"
    write_chart(chart)
    rows = [row("PF-W1520", 3, 8, "root"), {"code": "PF-W0000", "line": 2, "column": 9, "message": 'an "é"\n\\',
                                            "hint": "→ \U0001f4c8", "library": "made/Up/1"}]
    text = json.dumps(rows)
    contents = {text: rows, "[]": None, text[:-9]: None, "": None, "{}": None, "[1]": None, '[{"code": 1}]': None,
                "[NaN]": None, "no file": None}
    for program in both_programs(runner, planner, work):
        for content, expected in contents.items():
            path = work / "missing.json" if content == "no file" else given
            given.write_text(content, encoding="utf-8")
            result = subprocess.run([*program, "--so", module, "--ohlcv", chart, "--input-tf", "1", "--script-tf", "1",
                                     "--spill-dir", work, "--converter-warnings", path],
                                    capture_output=True, encoding="utf-8")
            assert result.returncode == 0, (program, content, result.stdout, result.stderr)
            assert json.loads(result.stdout)["diagnostics"].get("converter_warnings") == expected, (program, content)
            said = [line for line in result.stderr.splitlines() if line.startswith("warning: the report lacks")]
            assert said == ([] if expected or content == "[]" else [
                "warning: the report lacks what the converter warns of: "
                f"--converter-warnings {path} holds no such list"]), (program, content, result.stderr)


if __name__ == "__main__":
    cases = {case.__name__: case for case in (
        scripts, order, many, transpile_only, build_only, converters, window, files)}
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        cases[sys.argv[1]](*map(Path, sys.argv[2:]), Path(directory))
