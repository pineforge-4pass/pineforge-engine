#!/usr/bin/env python3
"""PineForge and PyneCore over the 100 corpus strategies on equal terms, in one command: the grades that
benchmarks/README.md names under Trades.

    git submodule update --init --checkout benchmarks/assets
    python3 benchmarks/equal_terms.py

It needs Docker, Python 3.11 or newer with venv and pip, and the network for the first run. It reads the strategies and the
price file in benchmarks/assets, a private repository, PineForge's released image, and PyneCore from PyPI, which goes into an
environment of its own. All that a run makes lies in one folder, benchmarks/_workdir/pineforge-equal-terms or the one of that
name under --work. Both versions are pinned below.

PineForge translates and runs strategy.pine. PyneCore runs strategy_pyne.py, the translation by PyneSys's compiler that is
committed beside it. Both are told two things and nothing else:

- The prices from the first bar of TradingView's own run on: 31 March 2025, for eleven strategies 5 April. Both get the same
  shortened file. For 042 TradingView's run began on 1 January 2020; it has a price file of its own, prices.csv in its folder,
  and both get that one. PyneCore could begin at the first bar by its option --from, too, but its requests for other
  timeframes then see the earlier prices, and fewer of its lists are right.
- The market's smallest quantity, 0.0001. PineForge gets it in the file with the market's data, PyneCore in its symbol file,
  where its converter has worked out 0.001 from the volumes.

compare.py grades both lists by the same rules. The program prints the counts and each strategy below excellent with what
fails. A run that breaks stands in the table as n/a with its message, never as a missing row, and the exit status is 1 then.
"""
from __future__ import annotations

import argparse
import contextlib
import csv
import io
import json
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from datetime import date, datetime, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import compare  # noqa: E402
from paths import BENCH, DATA, STRATEGIES  # noqa: E402

IMAGE = ("ghcr.io/pineforge-4pass/pineforge-release:2.0.0"
         "@sha256:c1e819ae41fc608bae1d99b7eaa586cf49da0e7122ed8f81068c0b7d395c924b")
PYNECORE = "6.18.1"
# PyneCore's command is built on typer and doesn't start beside every release of it. These are the two we ran together.
TYPER = {"6.18.1": "0.29.5", "6.10.3": "0.25.1"}
START, LATER_START = "2025-03-31", "2025-04-05"  # the first bar of TradingView's runs, 00:00 UTC
LATER_SLOTS = {37, 39, 43, 68, 69, 71, 72, 74, 77, 78, 88}  # run_all.sh names the same
OWN_PRICES = "prices.csv"  # in the folder of a strategy whose run began before the common price file does
SMALLEST_QUANTITY = "0.0001"  # BINANCE:ETHUSDT.P
FOLDER = "pineforge-equal-terms"  # everything that a run makes or deletes lies in this one folder
COLUMNS = ["Trade #", "Type", "Date and time", "Price", "Qty", "Net PnL", "Engine range-end"]


class Missing(Exception):
    """Something that both rows of the table need isn't there."""


def number(slot: Path) -> int:
    return int(slot.name.split("-", 1)[0])


def prices_of(slot: Path) -> str:
    """The folder of a strategy's prices: the common file from the first bar of TradingView's run on, or the strategy's own."""
    if (slot / OWN_PRICES).exists():
        return slot.name
    return LATER_START if number(slot) in LATER_SLOTS else START


def utc(ms: int) -> str:
    return datetime.fromtimestamp(ms / 1000, tz=timezone.utc).strftime("%Y-%m-%d %H:%M")


def run(words: list[str], what: str) -> str:
    """Run a command that has to work, and give back what it prints."""
    try:
        done = subprocess.run(words, stdin=subprocess.DEVNULL, capture_output=True, text=True)
    except OSError as error:
        raise Missing(f"{what}: {error}") from None
    if done.returncode != 0:
        said = [line.strip() for line in (done.stderr or done.stdout).splitlines() if line.strip()]
        raise Missing(f"{what} ends with {done.returncode}: {said[-1] if said else 'no message'}")
    return done.stdout


def price_files(work: Path, slots: list[Path]) -> list[Path]:
    """The folders with the prices: the committed file, cut at both first bars, and those that strategies have of their own.
    The first column is the bar's opening in Unix milliseconds."""
    lines = (DATA / "ETHUSDT_15.csv").read_text().splitlines(True)
    texts = {slot.name: (slot / OWN_PRICES).read_text() for slot in slots if (slot / OWN_PRICES).exists()}
    for day in (START, LATER_START):
        first = int(datetime.strptime(day, "%Y-%m-%d").replace(tzinfo=timezone.utc).timestamp() * 1000)
        texts[day] = "".join([lines[0], *(x for x in lines[1:] if int(x.split(",", 1)[0]) >= first)])
    for name, text in texts.items():
        (work / "prices" / name).mkdir(parents=True, exist_ok=True)
        (work / "prices" / name / "ETHUSDT_15.csv").write_text(text)
    return [work / "prices" / name for name in texts]


def install_pynecore(work: Path, version: str) -> Path:
    place = work / f"pynecore-{version}"
    pyne = place / "bin" / "pyne"
    if not pyne.exists():
        print(f"installing PyneCore {version} into {place}", flush=True)
        shutil.rmtree(place, ignore_errors=True)
        run([sys.executable, "-m", "venv", str(place)], "an environment for PyneCore")
        run([str(place / "bin" / "pip"), "install", "-q", f"pynesys-pynecore[cli]=={version}",
             *([f"typer=={TYPER[version]}"] if version in TYPER else [])], f"PyneCore {version} from PyPI")
    return pyne


def pynecore_prices(work: Path, pyne: Path, folders: list[Path]) -> None:
    """The price files in PyneCore's own form, by its own converter, and the market's step in its symbol file."""
    for folder in folders:
        run([str(pyne), "-w", str(pynecore_folder(work / "pyne-convert")), "data", "convert-from", "--provider", "benchmark",
             "--symbol", "ETHUSDT", "--timezone", "UTC", str(folder / "ETHUSDT_15.csv")], "PyneCore's converter")
        symbol = folder / "ETHUSDT_15.toml"
        text, places = re.subn(r"(?m)^mincontract = .*$", f"mincontract = {SMALLEST_QUANTITY}", symbol.read_text())
        if places != 1:
            raise Missing(f"{symbol} has {places} lines with mincontract, one was expected")
        symbol.write_text(text)


def pynecore_folder(folder: Path) -> Path:
    """The folders that PyneCore asks for before it starts."""
    for name in ("cache", "config", "data", "output", "scripts"):
        (folder / name).mkdir(parents=True, exist_ok=True)
    return folder


def write_list(path: Path, trades: list[dict]) -> None:
    """Both engines' lists in the same columns. Neither says more about its trades than the other."""
    with path.open("w", encoding="utf-8", newline="") as stream:
        out = csv.writer(stream)
        out.writerow(COLUMNS)
        for n, t in sorted(enumerate(trades, 1), reverse=True):
            out.writerow([n, f"Exit {t['side']}", utc(t["exit_time"]), t["exit_price"], t["qty"], t["pnl"],
                          "open" if t["open"] else ""])
            out.writerow([n, f"Entry {t['side']}", utc(t["entry_time"]), t["entry_price"], t["qty"], t["pnl"], ""])


def play_pineforge(slot: Path, work: Path, image: str, _pyne: Path) -> list[dict]:
    give = work / "in" / slot.name
    shutil.rmtree(give, ignore_errors=True)
    give.mkdir(parents=True)
    shutil.copy(slot / "strategy.pine", give / "strategy.pine")
    shutil.copy(work / "prices" / prices_of(slot) / "ETHUSDT_15.csv", give / "ohlcv.csv")
    (give / "syminfo.json").write_text(json.dumps({"mincontract": float(SMALLEST_QUANTITY)}))
    for item in (give, *give.iterdir()):  # the image runs as a user of its own
        item.chmod(0o755 if item.is_dir() else 0o644)
    printed = run(["docker", "run", "--rm", "--network", "none", "-v", f"{give}:/in:ro",
                   "-e", "PINEFORGE_SYMINFO=/in/syminfo.json", image], "PineForge")
    return [{**{k: t[k] for k in ("side", "entry_time", "exit_time", "entry_price", "exit_price", "qty", "pnl")},
             "open": bool(t.get("open_at_end"))} for t in json.loads(printed)["trades"]]


def play_pynecore(slot: Path, work: Path, _image: str, pyne: Path) -> list[dict]:
    folder = work / "pyne" / slot.name
    shutil.rmtree(folder, ignore_errors=True)
    pynecore_folder(folder)
    script = folder / "scripts" / "strategy_pyne.py"
    shutil.copy(slot / "strategy_pyne.py", script)
    prices = (work / "prices" / prices_of(slot) / "ETHUSDT_15.ohlcv").resolve()
    # A request for days, weeks or months of the same symbol wants a file by name: the same prices, which PyneCore joins itself.
    requests = [word for tf in ("D", "W", "M", "1D", "1W", "1M") for word in ("--security", f"{tf}={prices}")]
    run([str(pyne), "-w", str(folder), "run", str(script), str(prices), *requests, "--trade", str(folder / "trades.csv"),
         "--strat", str(folder / "stats.csv"), "--plot", str(folder / "plot.csv")], "PyneCore")
    trades: dict[int, dict[str, dict]] = {}
    with (folder / "trades.csv").open(encoding="utf-8", newline="") as stream:
        for row in csv.DictReader(stream):
            trades.setdefault(int(row["Trade #"]), {})[row["Type"].split()[0]] = row

    def ms(row: dict) -> int:
        return int(datetime.strptime(row["Date/Time"], "%Y-%m-%dT%H:%M:%S%z").timestamp() * 1000)

    return [{"side": t["Entry"]["Type"].split()[1], "entry_time": ms(t["Entry"]), "exit_time": ms(t["Exit"]),
             "entry_price": t["Entry"]["Price USDT"], "exit_price": t["Exit"]["Price USDT"], "qty": t["Entry"]["Contracts"],
             "pnl": t["Exit"]["Profit USDT"], "open": t["Exit"]["Signal"] == "Open"}
            for _, t in sorted(trades.items()) if len(t) == 2]


def play(slot: Path, work: Path, image: str, pyne: Path) -> list[str]:
    """Both runs of one strategy, laid beside its files where compare.py reads them. Returns the engines that broke."""
    place = work / "strategies" / slot.name
    shutil.rmtree(place, ignore_errors=True)
    place.mkdir(parents=True)
    for item in slot.iterdir():
        if item.is_file() and not item.name.endswith("_trades.csv") or item.name == "tv_trades.csv":
            (place / item.name).symlink_to(item.resolve())
    broken = []
    for engine, player in (("PineForge", play_pineforge), ("PyneCore", play_pynecore)):
        try:
            write_list(place / f"{engine.lower()}_trades.csv", player(slot, work, image, pyne))
        except (Missing, OSError, ValueError, KeyError) as error:
            (place / f"_{engine.lower()}_error.log").write_text(f"{type(error).__name__}: {error}\n")
            broken.append(engine)
    return broken


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--jobs", type=int, default=max(1, min(16, (os.cpu_count() or 2) // 2)), help="Runs at a time (default: %(default)s)")
    ap.add_argument("--slots", default="", help="Only these strategies, by number, for example 2,61,86 (default: all hundred)")
    ap.add_argument("--image", default=IMAGE, help="PineForge's image (default: the release 2.0.0)")
    ap.add_argument("--pynecore", default=PYNECORE, help="PyneCore's version on PyPI (default: %(default)s)")
    ap.add_argument("--work", type=Path, default=BENCH / "_workdir",
                    help=f"Where the program makes its folder {FOLDER}; it writes and deletes only inside that (default: %(default)s)")
    ap.add_argument("--out-dir", type=Path, help=f"Where the two reports go (default: {FOLDER})")
    args = ap.parse_args()
    work = args.work.resolve() / FOLDER
    wanted = {int(n) for n in args.slots.split(",") if n.strip()}
    try:
        slots = [s for s in sorted(STRATEGIES.iterdir()) if s.name[:3].isdigit()] if STRATEGIES.is_dir() else []
        if not slots or not (DATA / "ETHUSDT_15.csv").exists():
            raise Missing(f"no strategies in {STRATEGIES}: git submodule update --init --checkout benchmarks/assets")
        if unknown := sorted(wanted - {number(s) for s in slots}):
            raise Missing(f"no strategy with the number {', '.join(map(str, unknown))}")
        slots = [s for s in slots if not wanted or number(s) in wanted]
        if not shutil.which("docker"):
            raise Missing("Docker isn't here, and PineForge's released image needs it")
        work.mkdir(parents=True, exist_ok=True)
        shutil.rmtree(work / "strategies", ignore_errors=True)
        run(["docker", "pull", "-q", args.image], "PineForge's image")
        pyne = install_pynecore(work, args.pynecore)
        pynecore_prices(work, pyne, price_files(work, slots))
    except Missing as error:
        print(f"{error}\nNothing was run or graded.", file=sys.stderr)
        return 2
    release = re.sub(r"@.*", "", args.image).rsplit(":", 1)[-1]
    print(f"{len(slots)} strategies on PineForge {release} and PyneCore {args.pynecore}, {args.jobs} at a time", flush=True)
    with ThreadPoolExecutor(args.jobs) as pool:
        broken = list(pool.map(lambda s: play(s, work, args.image, pyne), slots))
    out = (args.out_dir or work).resolve()
    out.mkdir(parents=True, exist_ok=True)
    print("grading", flush=True)
    with contextlib.redirect_stdout(io.StringIO()):  # the same tables come below, with what fails
        compare.main([
            "--quiet", "--strategies", str(work / "strategies"), "--out-dir", str(out), "--engines", "PineForge,PyneCore",
            "--pending", "vectorbt=not told, see summary.md", "--summary-name", "summary-equal-terms.md",
            "--detail-name", "trade_comparison-equal-terms.md", "--note",
            "**Equal terms:** both engines read the same prices from the bar with which TradingView's own run began "
            "(31 March 2025, 00:00 UTC; 5 April for eleven strategies, 1 January 2020 for 042) and know the market's smallest quantity, "
            f"{SMALLEST_QUANTITY}. Account and averages are empty at that bar. PineForge {release} is the released image, PyneCore "
            f"{args.pynecore} the package from PyPI, both run on {date.today().isoformat()} by `equal_terms.py`."])
    print("\n" + (out / "summary-equal-terms.md").read_text(encoding="utf-8").split("## Tallies", 1)[1].strip())
    for engine in ("PineForge", "PyneCore"):
        if lost := [s.name[:3] for s, names in zip(slots, broken) if engine in names]:
            print(f"\n{engine} HAS NO LIST for {len(lost)} of {len(slots)} strategies: {' '.join(lost)}. They count as n/a above.")
    print(f"\nEvery strategy: {out / 'summary-equal-terms.md'}")
    return 1 if any(broken) else 0


if __name__ == "__main__":
    sys.exit(main())
