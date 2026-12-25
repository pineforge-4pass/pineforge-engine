#!/usr/bin/env python3
"""equal_terms.py tells both engines the same, and a run that breaks is a row of its own and never a missing one.

Docker and PyneCore are stand-ins here: each writes down the first bar and the smallest quantity it was given and answers with
TradingView's own trades, but for a strategy whose name ends in -breaks, where the one that is named stops with an error.

    python3 benchmarks/tests/test_equal_terms.py
"""
from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from datetime import datetime, timezone
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
BENCH = REPO_ROOT / "benchmarks"
sys.path.insert(0, str(BENCH))
import equal_terms  # noqa: E402

TAPE = """\
Trade number,Type,Date and time,Signal,Price USDT,Size (qty),Size (value),Net PnL USDT
1,Exit long,2025-04-06 06:00,Exit,3400,1,3400,10
1,Entry long,2025-04-06 00:45,Long,3390,1,3390,10
2,Exit short,2025-04-07 21:30,Exit,3380,1,3380,5
2,Entry short,2025-04-07 07:45,Short,3385,1,3385,5
3,Exit long,2025-04-08 12:00,Exit,3420,1,3420,20
3,Entry long,2025-04-08 02:15,Long,3400,1,3400,20
"""
STAND_IN = """\
#!{python}
import csv, json, re, sys
from datetime import datetime, timezone
from pathlib import Path

TOLD = Path({told!r})
tape = {{}}
for row in csv.DictReader({tape!r}.splitlines()):
    tape.setdefault(row["Trade number"], {{}})[row["Type"].split()[0]] = row


def when(text):
    return datetime.strptime(text, "%Y-%m-%d %H:%M").replace(tzinfo=timezone.utc)


def note(engine, slot, prices, step):
    first = prices.read_text().splitlines()[1].split(",")[0]
    with TOLD.open("a") as out:
        out.write(json.dumps([engine, slot, int(first), step]) + "\\n")
    if slot.endswith(engine.lower() + "-breaks"):
        sys.exit("RuntimeError: scripted failure of " + engine)


words = sys.argv[1:]
if words[0] == "run":  # docker run ... -v <folder>:/in:ro ... <image>
    give = Path(words[words.index("-v") + 1].split(":")[0])
    note("PineForge", give.name, give / "ohlcv.csv", json.loads((give / "syminfo.json").read_text())["mincontract"])
    print(json.dumps({{"trades": [
        {{"side": t["Entry"]["Type"].split()[1], "entry_time": int(when(t["Entry"]["Date and time"]).timestamp() * 1000),
          "exit_time": int(when(t["Exit"]["Date and time"]).timestamp() * 1000), "entry_price": float(t["Entry"]["Price USDT"]),
          "exit_price": float(t["Exit"]["Price USDT"]), "qty": 1.0, "pnl": float(t["Exit"]["Net PnL USDT"])}} for t in tape.values()]}}))
elif "convert-from" in words:  # pyne ... data convert-from ... <csv>
    source = Path(words[-1])
    source.with_suffix(".ohlcv").write_text(source.read_text())
    source.with_suffix(".toml").write_text("[symbol]\\nmintick = 0.01\\nmincontract = 0.00100000\\n")
elif "--trade" in words:  # pyne -w <folder> run <script> <prices> ...
    prices = Path(words[words.index("run") + 2])
    step = re.search(r"mincontract = (.*)", prices.with_suffix(".toml").read_text())[1]
    note("PyneCore", Path(words[1]).name, prices, float(step))
    with Path(words[words.index("--trade") + 1]).open("w") as out:
        out.write("Trade #,Bar Index,Type,Signal,Date/Time,Price USDT,Contracts,Profit USDT\\n")
        for number, sides in tape.items():
            for side in ("Entry", "Exit"):
                row = sides[side]
                out.write(f"{{number}},0,{{row['Type']}},x,{{when(row['Date and time']):%Y-%m-%dT%H:%M:%S+0000}},"
                          f"{{row['Price USDT']}},1,{{row['Net PnL USDT']}}\\n")
"""


def ms(day: str) -> int:
    return int(datetime.strptime(day, "%Y-%m-%d").replace(tzinfo=timezone.utc).timestamp() * 1000)


class EqualTerms(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="bench-equal-terms-")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        bench = self.root / "benchmarks"
        (bench / "assets" / "data").mkdir(parents=True)
        for name in ("equal_terms.py", "compare.py", "paths.py"):
            shutil.copy2(BENCH / name, bench / name)
        (self.root / "scripts").symlink_to(REPO_ROOT / "scripts")
        days = ("2024-10-19", "2025-03-30", "2025-03-31", "2025-04-04", "2025-04-05", "2025-04-09")
        (bench / "assets" / "data" / "ETHUSDT_15.csv").write_text(
            "timestamp,open,high,low,close,volume\n" + "".join(f"{ms(day)},1,1,1,1,1\n" for day in days))
        self.told = self.root / "told.jsonl"
        stand_in = STAND_IN.format(python=sys.executable, told=str(self.told), tape=TAPE)
        for place in (self.root / "bin" / "docker",
                      bench / "_workdir" / equal_terms.FOLDER / f"pynecore-{equal_terms.PYNECORE}" / "bin" / "pyne"):
            place.parent.mkdir(parents=True)
            place.write_text(stand_in)
            place.chmod(0o755)

    def play(self, *slots: str, path: str | None = None, words: tuple[str, ...] = ()) -> subprocess.CompletedProcess:
        for name in slots:
            slot = self.root / "benchmarks" / "assets" / "strategies" / name
            slot.mkdir(parents=True)
            for file, text in (("strategy.pine", "//@version=6\n"), ("strategy_pyne.py", ""), ("generated.cpp", ""),
                               ("tv_trades.csv", TAPE), ("inputs.json", '{"tv_trades_csv_tz": "utc"}\n')):
                (slot / file).write_text(text)
            if name.startswith("042"):
                (slot / equal_terms.OWN_PRICES).write_text("timestamp,open,high,low,close,volume\n" + "".join(
                    f"{ms(day)},1,1,1,1,1\n" for day in ("2020-01-01", "2025-04-09")))
        return subprocess.run([sys.executable, "-B", str(self.root / "benchmarks" / "equal_terms.py"), *words], capture_output=True,
                              text=True, env={**os.environ, "PATH": path or f"{self.root / 'bin'}:{os.environ['PATH']}"})

    def summary(self) -> str:
        return (self.root / "benchmarks" / "_workdir" / equal_terms.FOLDER / "summary-equal-terms.md").read_text(encoding="utf-8")

    def test_both_engines_are_told_the_same(self) -> None:
        done = self.play("002-early", "037-later", "042-its-own")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        told = sorted(json.loads(line) for line in self.told.read_text().splitlines())
        first = {"002-early": "2025-03-31", "037-later": "2025-04-05", "042-its-own": "2020-01-01"}
        self.assertEqual(told, [[engine, slot, ms(day), 0.0001] for engine in ("PineForge", "PyneCore") for slot, day in first.items()])
        for engine in ("PineForge", "PyneCore"):
            self.assertRegex(done.stdout, rf"all \(3\) \| {engine} \| 3 \| 9 \| 9 \| 3 \|")

    def test_a_run_that_breaks_is_a_row_with_its_reason(self) -> None:
        for engine, other in (("PineForge", "PyneCore"), ("PyneCore", "PineForge")):
            with self.subTest(engine):
                shutil.rmtree(self.root / "benchmarks" / "assets" / "strategies", ignore_errors=True)
                slot = f"002-{engine.lower()}-breaks"
                done = self.play("001-good", slot)
                self.assertEqual(done.returncode, 1, done.stdout + done.stderr)
                self.assertIn(f"{engine} HAS NO LIST for 1 of 2 strategies: 002.", done.stdout)
                self.assertNotIn(f"{other} HAS NO LIST", done.stdout)
                row = next(line for line in self.summary().splitlines() if line.startswith(f"| {slot} | corpus | strict"))
                self.assertEqual((row.count("n/a"), row.count("excellent")), (1, 1), row)
                self.assertIn(f"scripted failure of {engine}", row)

    def test_a_run_leaves_the_files_beside_its_own_folder_alone(self) -> None:
        # Somebody who writes Pine scripts has a folder called strategies, and may name the one above it.
        desk = self.root / "desk"
        shutil.copytree(self.root / "benchmarks" / "_workdir" / equal_terms.FOLDER, desk / equal_terms.FOLDER)
        mine = [desk / name for name in ("strategies/mine.pine", "strategies/002-early/mine.pine", "in/002-early/ohlcv.csv", "pyne/002-early/x",
                                         "prices/2025-03-31/ETHUSDT_15.csv", f"pynecore-{equal_terms.PYNECORE}/x", "summary-equal-terms.md")]
        for file in mine:
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_text(f"mine: {file.name}")
        for again in range(2):
            done = self.play(*(() if again else ("002-early",)), words=("--work", str(desk)))
            self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
            self.assertEqual([file.read_text() for file in mine], [f"mine: {file.name}" for file in mine])
            self.assertEqual({path.relative_to(desk).parts[0] for path in desk.rglob("*") if path.is_file() and path not in mine}, {equal_terms.FOLDER})

    def test_nothing_is_graded_when_an_engine_is_not_there(self) -> None:
        done = self.play("002-early", path=str(self.root))
        self.assertEqual(done.returncode, 2, done.stdout + done.stderr)
        self.assertIn("Docker isn't here", done.stderr)
        self.assertIn("Nothing was run or graded.", done.stderr)

    def test_the_later_strategies_are_those_of_run_all(self) -> None:
        named = re.search(r'^LATER_SLOTS="([\d ]+)"$', (BENCH / "run_all.sh").read_text(), re.M)[1]
        self.assertEqual({int(n) for n in named.split()}, equal_terms.LATER_SLOTS)
        starts = re.findall(r"start=(\d{13})", (BENCH / "run_all.sh").read_text())
        self.assertEqual({int(n) for n in starts}, {ms(equal_terms.START), ms(equal_terms.LATER_START)})


if __name__ == "__main__":
    unittest.main()
