"""New metadata never authorizes an unproven stream before durable startup."""
import subprocess
from pathlib import Path
import sys
import tempfile

# The chart period on which a live run takes the library, by docs/strategy-capabilities.md,
# "Confirmed-bar extension": every request.security of the chart's own symbol whose period isn't
# below the chart's, with any expression, any gaps and any number of them, on closed bars, and a
# varip on every chart period. A period of several days (5D) stays refused.
TAKEN = {"refused_clock_7": "1", "refused_clock_M": "1", "refused_clock_W": "1", "refused_expression": "1",
         "refused_gaps": "1", "refused_two_requests": "1", "varip": "5", "htf60_close": "60"}


def main():
    runner, *libraries = sys.argv[1:]
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        warmup = root / "warmup.csv"
        warmup.write_text("timestamp,open,high,low,close,volume\n1577836800000,100,101,99,100,10\n")
        feed = root / "feed.jsonl"
        feed.write_text("")
        for index, argument in enumerate(libraries):
            name, library = argument.split("=", 1)
            pooc = name.startswith(("pooc_", "refused_pooc_")) or name == "htf15_sma_pooc"
            declaration = "process_orders_on_close" if pooc else "request.security"
            refused = name.startswith("refused_") and name not in TAKEN
            contexts = [("bars", "1", [])] if refused or pooc else [("ticks", "1", [])]
            if not refused:
                if pooc:
                    contexts.append(("ticks", "1", []))
                contexts.extend(("bars", "1", options) for options in (
                    ["--timezone", "Asia/Taipei"], ["--chart-timezone", "America/New_York"],
                    ["--session", "0930-1600"]))
            if pooc:
                contexts.extend(("bars", "1", ["--override", setting]) for setting in (
                    "slippage=1", "process_orders_on_close=false", "process_orders_on_close=true"))
            if name == "pooc_dual_stop":
                contexts.append(("bars", "5", []))
            taken = ("bars", TAKEN.get(name), [])
            if name in TAKEN:
                contexts.append(taken)
            for context_index, (mode, timeframe, options) in enumerate(contexts):
                if name == "varip":
                    declaration = "intrabar_persistence"
                elif not name.startswith("refused_"):
                    declaration = "process_orders_on_close" if pooc else "request.security"
                ledger = root / f"{index}-{context_index}.sqlite"
                controls = root / f"{index}-{context_index}.control"
                health = root / f"{index}-{context_index}.status"
                result = subprocess.run([runner, "run", "--strategy", library, "--warmup", str(warmup),
                    "--feed", str(feed), "--ledger", str(ledger), "--mode", mode,
                    "--script-tf", timeframe, "--symbol", "BINANCE:ETHUSDT.P",
                    "--control-dir", str(controls), "--status-file", str(health)] + options,
                    capture_output=True, text=True)
                if (mode, timeframe, options) == taken:
                    assert result.returncode == 0 and ledger.exists(), (name, result)
                    print(f"confirmed admission {name} script={timeframe}: ledger PASS", flush=True)
                    continue
                assert result.returncode == 1 and declaration in result.stderr, (name, result)
                assert not ledger.exists() and not list(root.glob(ledger.name + "*"))
                assert not controls.exists() and not health.exists()
                print(f"confirmed refusal {name} mode={mode} script={timeframe} options={options}: {declaration} before ledger/control/status PASS", flush=True)


if __name__ == "__main__":
    main()
