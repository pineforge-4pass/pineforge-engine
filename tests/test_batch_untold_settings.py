# SPDX-License-Identifier: Apache-2.0
"""A library without the settings interface runs, and the report says that it tells no setting."""
import json
from pathlib import Path
import sys
import tempfile

from test_batch_aux_security import HEADER, MINUTE, START, bar, invoke
from test_batch_missing_values import RUN_JSON, load

# The settings of the script stand in its C++ text. Only the digest of that file is taken.
SOURCE = """GeneratedStrategy() {
    pineforge::source::PineStrategyConfig cfg{};
    cfg.initial_capital = 10000.0;
    configure_pine_strategy(cfg);
}
void init() { get_input_int("Length", 10); }
"""
INPUTS, OVERRIDES = {"Length": "5"}, {"commission_value": "2"}
UNTOLD = {"status": "unresolved", "reason": "foreign_unverified_source", "raw_default": None}


def run(runner, module, work):
    chart, source = work / "chart.csv", work / "strategy.cpp"
    chart.write_text(HEADER + "".join(bar(START + i * MINUTE, 100 + i) for i in range(6)),
                     encoding="utf-8")
    source.write_text(SOURCE, encoding="utf-8")
    options = ["--so", module, "--ohlcv", chart, "--input-tf", "1", "--script-tf", "1",
               "--spill-dir", work, "--generated-cpp", source, "--transpiled", "true",
               "--inputs", json.dumps(INPUTS), "--overrides", json.dumps(OVERRIDES)]
    names = []
    for host in ([runner], [sys.executable, "-B", RUN_JSON]):
        report = load(invoke([*host, *options], 0))
        # The run took what it was given: a profit of 4 less a fee of 2 for each of two orders.
        assert [row["pnl"] for row in report["trades"]] == [0], report["trades"]
        told = report["fingerprint"]["provenance"]
        assert told["applied"] == {"inputs": INPUTS, "overrides": OVERRIDES}, told
        assert told["inputs"] == {"Length": {"type": "unknown", "default": None, "value": None,
                                             "resolution": UNTOLD}}, told
        assert set(told["strategy"].values()) == {None}, told
        assert told["strategy_resolution"] == dict.fromkeys(told["strategy"], UNTOLD), told
        names.append(set(told["strategy"]))
    assert names[0] == names[1] and len(names[0]) == 10, names


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(*map(Path, sys.argv[1:]), Path(directory))
