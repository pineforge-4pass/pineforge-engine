"""New metadata never authorizes an unproven stream before durable startup."""
import subprocess
from pathlib import Path
import sys
import tempfile

# The chart period on which a live run takes the library, by docs/strategy-capabilities.md,
# "Confirmed-bar extension": every request.security of the chart's own symbol whose period isn't
# below the chart's, with any expression, any gaps and any number of them, on closed bars, and a
# varip on every chart period, both in every market. The same page: an empty symbol is a spelling of
# the chart's own ("Same-chart symbols are spelled ..."), and a period that comes from an input is
# judged once the run has begun, if the library exports the requested-periods receipt.
TAKEN = {"refused_clock_5D": "1", "refused_clock_7": "1", "refused_clock_M": "1", "refused_clock_W": "1",
         "refused_expression": "1", "refused_gaps": "1", "refused_two_requests": "1",
         "refused_empty_symbol": "1", "refused_dynamic": "1",
         "varip": "5", "htf60_close": "60"}

# Two scripts stop by themselves on their first bar, as they do on TradingView: an entry needs an id,
# and an id that has an order in one direction can't take the other. The live run says so in its words.
STOPPED = {"refused_pooc_empty_entry_id": "The 'strategy.entry' call requires a non-empty 'id'.",
           "refused_pooc_mixed_bracket": "The 'strategy.entry' call already generated an order with the 'S' ID"
                                         " in the 'short' direction, which cannot be changed to 'long'."}
# With a tick of slippage the second script's short order for all of the equity costs more than there
# is, so it isn't placed and the long one stands alone (docs/order-machine.md, "Sizing from money" and
# "Funds at the call").
RUNS = ("refused_pooc_mixed_bracket", ["--override", "slippage=1"])


def main():
    runner, *libraries = sys.argv[1:]
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        warmup = root / "warmup.csv"
        # One bar at 10:00 UTC on a Thursday, when each market below is open.
        warmup.write_text("timestamp,open,high,low,close,volume\n1577959200000,100,101,99,100,10\n")
        feed = root / "feed.jsonl"
        feed.write_text("")
        for index, argument in enumerate(libraries):
            name, library = argument.split("=", 1)
            pooc = name.startswith(("pooc_", "refused_pooc_")) or name == "htf15_sma_pooc"
            declaration = ("process_orders_on_close" if pooc else
                           "intrabar_persistence" if name == "varip" else "request.security")
            taken = [("bars", TAKEN[name], [])] if name in TAKEN else []
            if pooc:
                # Orders on the close are taken on closed bars, whatever the order and the override.
                taken = [("bars", "1", [])] + [("bars", "1", ["--override", setting]) for setting in (
                    "slippage=1", "process_orders_on_close=false", "process_orders_on_close=true")]
                if name == "pooc_dual_stop":
                    taken.append(("bars", "5", []))
            refused = name.startswith("refused_") and not taken
            contexts = [("bars", "1", [])] if refused else [("ticks", "1", [])]
            if not refused and not pooc:
                taken.extend(("bars", "1", options) for options in (
                    ["--timezone", "Asia/Taipei"], ["--chart-timezone", "America/New_York"],
                    ["--session", "0930-1600"]))
            for context_index, (mode, timeframe, options) in enumerate(contexts + taken):
                ledger = root / f"{index}-{context_index}.sqlite"
                controls = root / f"{index}-{context_index}.control"
                health = root / f"{index}-{context_index}.status"
                result = subprocess.run([runner, "run", "--strategy", library, "--warmup", str(warmup),
                    "--feed", str(feed), "--ledger", str(ledger), "--mode", mode,
                    "--script-tf", timeframe, "--symbol", "BINANCE:ETHUSDT.P",
                    "--control-dir", str(controls), "--status-file", str(health)] + options,
                    capture_output=True, text=True)
                if (mode, timeframe, options) in taken and name in STOPPED and (name, options) != RUNS:
                    assert result.returncode == 1 and STOPPED[name] in result.stderr, (name, result)
                    print(f"confirmed stop {name} script={timeframe} options={options}: the script's own error PASS", flush=True)
                    continue
                if (mode, timeframe, options) in taken:
                    assert result.returncode == 0 and ledger.exists(), (name, result)
                    print(f"confirmed admission {name} script={timeframe} options={options}: ledger PASS", flush=True)
                    continue
                assert result.returncode == 1 and declaration in result.stderr, (name, result)
                assert not ledger.exists() and not list(root.glob(ledger.name + "*"))
                assert not controls.exists() and not health.exists()
                print(f"confirmed refusal {name} mode={mode} script={timeframe} options={options}: {declaration} before ledger/control/status PASS", flush=True)


if __name__ == "__main__":
    main()
