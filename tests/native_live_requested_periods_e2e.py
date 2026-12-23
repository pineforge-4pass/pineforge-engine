"""The live runner judges a period that comes from an input by what the run has registered."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

from test_native_live_limit_fill_penetration import capabilities_json, run_live, write_feed, write_warmup

# The small library of test_live_contract_plugins.cpp, with a request whose period is the input
# "Higher". Like a converted library it tells the period only once the run has begun. "bar by bar"
# stands for a script that works the period out on each bar: no run registers that one.
LIBRARY = r'''
#include <pineforge/pineforge.h>
#include <cstring>
#include <string>

#define PF_LIVE_CONTRACT_ABSENT 1
#define strategy_set_input first_set_input
#define strategy_stream_begin first_stream_begin
#include "test_live_contract_plugins.cpp"
#undef strategy_set_input
#undef strategy_stream_begin

namespace {
std::string higher = "\"240\"", registered = "null";

int receipt(const std::string& text, char* json, size_t capacity, size_t* required) {
    *required = text.size() + 1;
    if (!json || capacity < *required) return PF_SETTINGS_BUFFER_TOO_SMALL;
    std::memcpy(json, text.c_str(), *required);
    return PF_SETTINGS_OK;
}
}

extern "C" {
PF_API void strategy_set_input(pf_strategy_t, const char*, const char* value) {
    const std::string text = value;
    higher = text == "bar by bar" ? "null" : '"' + text + '"';
}
PF_API int strategy_stream_begin(pf_strategy_t state, const pf_bar_t* bars, int count,
                                 const char* input_tf, const char* script_tf) {
    registered = higher;
    return first_stream_begin(state, bars, count, input_tf, script_tf);
}
PF_API uint32_t strategy_capabilities_api_version(void) { return PF_CAPABILITIES_API_VERSION; }
PF_API int strategy_capabilities_receipt(pf_strategy_t, char* json, size_t capacity, size_t* required,
                                         char*, size_t) {
    return receipt(CAPABILITIES, json, capacity, required);
}
PF_API uint32_t strategy_confirmed_bar_api_version(void) { return 1; }
PF_API int strategy_confirmed_bar_receipt(pf_strategy_t, char* json, size_t capacity, size_t* required,
                                          char*, size_t) {
    return receipt(CONFIRMED, json, capacity, required);
}
PF_API uint32_t strategy_requested_periods_api_version(void) { return 1; }
PF_API int strategy_requested_periods_receipt(pf_strategy_t, char* json, size_t capacity, size_t* required,
                                              char*, size_t) {
    return receipt("{\"periods\":[" + registered + "],\"version\":1}", json, capacity, required);
}
}
'''
REQUEST = {"function": "request.security", "symbol": "syminfo.tickerid", "timeframe": "higher",
           "lookahead": "barmerge.lookahead_off", "gaps": "barmerge.gaps_off", "heikinashi": False,
           "feed": "chart"}
RECEIPTS = {
    "CAPABILITIES": {**json.loads(capabilities_json("0")), "requests": [REQUEST],
                     "unresolved": ["request.security[0].timeframe"]},
    "CONFIRMED": {"version": 1, "requests": [{**REQUEST, "expression": "close"}], "orders": [],
                  "intrabar_persistence": False},
}

# The rule of docs/strategy-capabilities.md, "Confirmed-bar extension", on a chart of one minute:
# the chart's own period, which an empty text means too, or a longer one, from finer closed bars too
# and in every market. The warmup's one bar opens on a Thursday at 08:00 in Taipei and at 10:00 two
# zones further east. In the hours of LONGER_CLOSE a bar of 60 minutes can open in the break and end at
# 12:05, before it has traded (docs/pages/mtf.md), and one of 30 minutes can't.
LONGER_CLOSE = ["--timezone", "Etc/GMT-10", "--session", "1000-1200E1000-1205U1245-1500"]
RUNS = (
    ([], None),
    (["--input-tf", "30S"], None),
    (["--timezone", "Asia/Taipei", "--session", "0800-1345"], None),
    ([*LONGER_CLOSE, "--input", "Higher=30"], None),
    ([*LONGER_CLOSE, "--input", "Higher=60"], "request.security.timeframe (60: with these trading hours"),
    (["--input", "Higher=1"], None),
    (["--input", "Higher="], None),
    (["--input", "Higher=30S"], "request.security.timeframe (30S is below the chart's 1"),
    (["--input", "Higher=bar by bar"],
     "request.security.timeframe (a live run has to know the period before it starts: higher)"),
)


def main():
    runner, compiler, *folders = sys.argv[1:]
    with tempfile.TemporaryDirectory(prefix="pineforge-requested-periods-") as temporary:
        root = Path(temporary)
        source, library = root / "library.cpp", root / "library.so"
        source.write_text("".join(f'#define {name} R"JSON({json.dumps(receipt)})JSON"\n'
                                  for name, receipt in RECEIPTS.items()) + LIBRARY)
        subprocess.run([compiler, "-std=c++17", "-shared", "-fPIC", *(f"-I{folder}" for folder in folders),
                        str(source), "-o", str(library)], check=True)
        warmup, halves, feed = root / "warmup.csv", root / "halves.csv", root / "feed.jsonl"
        write_warmup(warmup)
        halves.write_text(warmup.read_text() + "30000,102,103,101,102,4\n")
        write_feed(feed, [])
        for index, (options, refusal) in enumerate(RUNS):
            ledger = root / f"{index}.sqlite3"
            history = halves if "--input-tf" in options else warmup
            result = run_live(runner, library, history, feed, ledger, extra=options, expect_ok=refusal is None)
            assert (refusal or "") in result.stderr, (options, result.stderr)
            assert ledger.exists() == (refusal is None), (options, "a refused run makes no ledger")
    print(f"requested periods: {len(RUNS)} runs PASS")


if __name__ == "__main__":
    main()
