"""Engine #1161: red-first runner tests for backtest_fill_limits_assumption /
limit_fill_penetration_ticks across all four runner input paths plus live == replay."""
import json
import os
import sqlite3
import subprocess
import sys
import tempfile
from pathlib import Path


PLUGIN_CPP = r"""
#include <pineforge/pineforge.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifndef PLUGIN_DECLARED
#define PLUGIN_DECLARED 0
#endif

namespace {
struct LimitPluginState {
    double price_tick = 1.0;
    double limit_price = 100.0;
    uint32_t penetration_ticks = PLUGIN_DECLARED;  // the number of the script itself
    bool resting = false;
    bool filled = false;
    int32_t bar_index = 0;
    uint64_t next_seq = 1;
    uint64_t state_hash = 14695981039346656037ULL;
    int64_t bars_processed = 0;
    std::vector<pf_stream_order_action_t> actions;
    std::vector<pf_equity_point_t> equity_points;
};

uint64_t fnv_mix(uint64_t h, uint64_t v) {
    h ^= v;
    h *= 1099511628211ULL;
    return h == 0 ? 1ULL : h;
}

int write_receipt_buf(const char* text, char* json, size_t capacity,
                      size_t* required, char* error, size_t error_capacity) {
    if (!required) {
        if (error && error_capacity) std::snprintf(error, error_capacity, "null required");
        return PF_SETTINGS_INVALID_ARGUMENT;
    }
    const size_t need = std::strlen(text) + 1;
    *required = need;
    if (!json || capacity < need) {
        if (error && error_capacity) std::snprintf(error, error_capacity, "buffer too small");
        return PF_SETTINGS_BUFFER_TOO_SMALL;
    }
    std::memcpy(json, text, need);
    if (error && error_capacity) error[0] = '\0';
    return PF_SETTINGS_OK;
}

// The library's own setter takes the number when the settings receipt lists it.
bool own_setter_takes(const char* key) {
#ifdef PLUGIN_SETTINGS_JSON
    return key && std::strcmp(key, "backtest_fill_limits_assumption") == 0 && std::strstr(PLUGIN_SETTINGS_JSON, key);
#else
    (void)key;
    return false;
#endif
}
}  // namespace

extern "C" {
PF_API int pf_abi_version(void) { return PF_ABI_VERSION; }
PF_API int strategy_stream_api_version(void) { return 1; }
PF_API int strategy_execution_contract(pf_strategy_t s) {
    return s ? PF_EXECUTION_CONTRACT_NATIVE_MARKET_V1 : -1;
}
PF_API pf_strategy_t strategy_create(const char*) { return new LimitPluginState(); }
PF_API void strategy_free(pf_strategy_t s) { delete static_cast<LimitPluginState*>(s); }
PF_API const char* strategy_get_last_error(pf_strategy_t s) { return s ? "" : nullptr; }
PF_API void strategy_set_input(pf_strategy_t, const char*, const char*) {}
PF_API void strategy_set_override(pf_strategy_t, const char*, const char*) {}
PF_API void strategy_set_syminfo_timezone(pf_strategy_t, const char*) {}
PF_API void strategy_set_chart_timezone(pf_strategy_t, const char*) {}
PF_API void strategy_set_syminfo_session(pf_strategy_t, const char*) {}
PF_API int strategy_set_syminfo_string(pf_strategy_t s, const char*, const char*) { return s ? 0 : -1; }
PF_API void strategy_set_syminfo_mintick(pf_strategy_t s, double mintick) {
    if (s && mintick > 0.0) static_cast<LimitPluginState*>(s)->price_tick = mintick;
}
PF_API void strategy_set_syminfo_pointvalue(pf_strategy_t, double) {}
PF_API void strategy_set_syminfo_metadata(pf_strategy_t s, const char* key, double value) {
    if (!s || !key) return;
    if (std::strcmp(key, "backtest_fill_limits_assumption") == 0) {
        auto* st = static_cast<LimitPluginState*>(s);
        st->penetration_ticks = value >= 0.0 ? static_cast<uint32_t>(std::llround(value)) : 0u;
        // Nobody else may write a number that the library's own setter takes: this one never fills.
        if (own_setter_takes(key)) st->penetration_ticks = 1000;
    }
}
#ifdef PLUGIN_NATIVE
PF_API int strategy_configure_native_v1(pf_strategy_t s, const pf_native_run_spec_v1* spec) {
    if (!s || !spec || spec->struct_size != sizeof(pf_native_run_spec_v1)) return -1;
    auto* st = static_cast<LimitPluginState*>(s);
    st->price_tick = spec->price_tick;
    st->penetration_ticks = spec->limit_fill_penetration_ticks;
    return 0;
}
#endif
PF_API int strategy_stream_begin(pf_strategy_t s, const pf_bar_t* warmup_bars, int n_warmup,
                                 const char*, const char*) {
    if (!s || !warmup_bars || n_warmup <= 0) return -1;
    auto* st = static_cast<LimitPluginState*>(s);
    st->resting = true;
    st->filled = false;
    st->bar_index = n_warmup - 1;
    st->next_seq = 1;
    st->bars_processed = n_warmup;
    st->actions.clear();
    st->equity_points.clear();
    for (int i = 0; i < n_warmup; ++i)
        st->equity_points.push_back(pf_equity_point_t{warmup_bars[i].timestamp, 10000.0, 0.0});
    st->state_hash = fnv_mix(14695981039346656037ULL, st->penetration_ticks);
    return 0;
}
PF_API int strategy_stream_push_bar(pf_strategy_t s, const pf_bar_t* bar) {
    if (!s || !bar) return -1;
    auto* st = static_cast<LimitPluginState*>(s);
    ++st->bar_index;
    ++st->bars_processed;
    if (st->resting && !st->filled) {
        const double required = st->limit_price - static_cast<double>(st->penetration_ticks) * st->price_tick;
        double fill_price = 0.0;
        bool hit = false;
        if (bar->open <= st->limit_price) {
            hit = true;
            fill_price = bar->open;
        } else if (bar->low <= required) {
            hit = true;
            fill_price = st->limit_price;
        }
        if (hit) {
            st->filled = true;
            st->resting = false;
            pf_stream_order_action_t act{};
            act.sequence = st->next_seq++;
            act.timestamp_ms = bar->timestamp;
            act.bar_index = st->bar_index;
            act.is_entry = 1;
            act.is_long = 1;
            act.quantity = 1.0;
            act.price = fill_price;
            act.order_id = "L1";
            act.comment = "";
            act.entry_incarnation = 1;
            st->actions.push_back(act);
        }
    }
    st->state_hash = fnv_mix(st->state_hash, static_cast<uint64_t>(bar->timestamp));
    st->state_hash = fnv_mix(st->state_hash, st->penetration_ticks);
    st->state_hash = fnv_mix(st->state_hash, st->filled ? 1ULL : 0ULL);
    st->equity_points.push_back(pf_equity_point_t{bar->timestamp, 10000.0, 0.0});
    return 0;
}
PF_API int strategy_stream_push_tick(pf_strategy_t s, const pf_trade_tick_t*) { return s ? 0 : -1; }
PF_API int strategy_stream_advance_time(pf_strategy_t s, int64_t) { return s ? 0 : -1; }
PF_API int strategy_stream_order_actions_len(pf_strategy_t s) {
    return s ? static_cast<int>(static_cast<LimitPluginState*>(s)->actions.size()) : -1;
}
PF_API int strategy_stream_order_action_get(pf_strategy_t s, int index, pf_stream_order_action_t* out) {
    if (!s || !out) return -1;
    auto* st = static_cast<LimitPluginState*>(s);
    if (index < 0 || static_cast<size_t>(index) >= st->actions.size()) return -1;
    *out = st->actions[static_cast<size_t>(index)];
    return 0;
}
PF_API void strategy_stream_order_actions_clear(pf_strategy_t s) {
    if (s) static_cast<LimitPluginState*>(s)->actions.clear();
}
PF_API uint64_t strategy_stream_state_hash(pf_strategy_t s) {
    return s ? static_cast<LimitPluginState*>(s)->state_hash : 0;
}
PF_API int strategy_stream_fill_report(pf_strategy_t s, pf_report_t* out) {
    if (!s || !out) return -1;
    auto* st = static_cast<LimitPluginState*>(s);
    std::memset(out, 0, sizeof(*out));
    out->input_bars_processed = st->bars_processed;
    out->script_bars_processed = st->bars_processed;
    out->input_tf_seconds = 60;
    out->script_tf_seconds = 60;
    out->script_tf_ratio = 1;
    if (!st->equity_points.empty()) {
        out->equity_curve = static_cast<pf_equity_point_t*>(
            std::calloc(st->equity_points.size(), sizeof(pf_equity_point_t)));
        std::memcpy(out->equity_curve, st->equity_points.data(),
                    st->equity_points.size() * sizeof(pf_equity_point_t));
        out->equity_curve_len = static_cast<int64_t>(st->equity_points.size());
    }
    return 0;
}
PF_API void report_free(pf_report_t* report) {
    if (!report) return;
    std::free(report->equity_curve);
    report->equity_curve = nullptr;
    report->equity_curve_len = 0;
}
#ifdef PLUGIN_CAP_JSON
PF_API uint32_t strategy_capabilities_api_version(void) { return PF_CAPABILITIES_API_VERSION; }
PF_API int strategy_capabilities_receipt(pf_strategy_t s, char* json, size_t capacity,
                                         size_t* required, char* error, size_t error_capacity) {
    if (!s) return PF_SETTINGS_INVALID_ARGUMENT;
    return write_receipt_buf(PLUGIN_CAP_JSON, json, capacity, required, error, error_capacity);
}
#endif
#ifdef PLUGIN_SETTINGS_JSON
PF_API uint32_t strategy_settings_api_version(void) { return PF_SETTINGS_API_VERSION; }
PF_API int strategy_create_checked(const char* params_json, pf_strategy_t* out,
                                   char* error, size_t error_capacity) {
    if (!out || (params_json && params_json[0] != '\0')) {
        if (error && error_capacity) std::snprintf(error, error_capacity, "invalid params");
        return PF_SETTINGS_INVALID_ARGUMENT;
    }
    *out = new LimitPluginState();
    return PF_SETTINGS_OK;
}
PF_API int strategy_set_input_checked(pf_strategy_t, const char*, const char*, char*, size_t) {
    return PF_SETTINGS_OK;
}
PF_API int strategy_set_override_checked(pf_strategy_t s, const char* key, const char* value,
                                         char* error, size_t error_capacity) {
    if (own_setter_takes(key)) {
        if (s && value && value[0] >= '0' && value[0] <= '5' && !value[1]) {
            static_cast<LimitPluginState*>(s)->penetration_ticks = static_cast<uint32_t>(value[0] - '0');
            return PF_SETTINGS_OK;
        }
        std::snprintf(error, error_capacity, "expected a whole number from 0 to 5");
        return PF_SETTINGS_INVALID_ARGUMENT;
    }
    if (error && error_capacity)
        std::snprintf(error, error_capacity, "unsupported override: %s", key ? key : "");
    return PF_SETTINGS_INVALID_ARGUMENT;
}
PF_API int strategy_get_effective_settings(pf_strategy_t s, char* json, size_t capacity,
                                           size_t* required, char* error, size_t error_capacity) {
    if (!s) return PF_SETTINGS_INVALID_ARGUMENT;
    return write_receipt_buf(PLUGIN_SETTINGS_JSON, json, capacity, required, error, error_capacity);
}
#endif
}
"""


def capabilities_json(assumption_literal):
    return (
        '{"version":1,"declarations":{'
        '"calc_on_every_tick":false,"calc_on_order_fills":false,'
        '"process_orders_on_close":false,"use_bar_magnifier":false,'
        '"fill_orders_on_standard_ohlc":false,'
        f'"backtest_fill_limits_assumption":{assumption_literal},'
        '"currency":"currency.NONE","timeframe":"",'
        '"timeframe_gaps":false,"dynamic_requests":false,'
        '"calc_on_every_history_tick":false},'
        '"requests":[],"requirements":{'
        '"auxiliary_security_feeds":false,"native_security_feeds":false,'
        '"fx_curve":false,"recorded_series":false,'
        '"historical_probe_overrides":false,"intrabar_persistence":false},'
        '"unresolved":[]}'
    )


def settings_json(*names):
    """The settings receipt of a library whose own setter takes these overrides (docs/checked-settings.md)."""
    return json.dumps({'version': 1, 'inputs': [], 'overrides': [
        {'name': name, 'type': 'int', 'default': '1', 'effective_value': '1'} for name in names]})


def build_plugin(root, include_dirs, name, defines):
    src = root / f'{name}.cpp'
    so = root / f'lib{name}.so'
    header = []
    for key, val in defines.items():
        if val is None:
            header.append(f'#define {key} 1')
        elif isinstance(val, int):
            header.append(f'#define {key} {val}')
        else:
            header.append(f'#define {key} R"PF_JSON({val})PF_JSON"')
    src.write_text('\n'.join(header) + '\n' + PLUGIN_CPP)
    cxx = os.environ.get('CXX', 'c++')
    cmd = [cxx, '-shared', '-fPIC', '-std=c++17', '-O2']
    for inc in include_dirs:
        cmd += ['-I', str(inc)]
    cmd += [str(src), '-o', str(so)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    assert res.returncode == 0, (name, cmd, res.stdout, res.stderr)
    return so


def write_warmup(path):
    path.write_text('timestamp,open,high,low,close,volume\n0,102,103,101,102,4\n')


def write_feed(path, bars):
    rows = [{'type': 'bar', 'bar': b} for b in bars]
    path.write_text(''.join(json.dumps(r) + '\n' for r in rows))


def write_native_cfg(path, penetration='OMIT', price_tick=1.0):
    body = {
        'run': {'session_key': 'limit-pen-1', 'run_number': 1},
        'clock': {
            'input_tf': '1', 'script_tf': '1',
            'timezone': 'UTC', 'session': '24x7', 'chart_timezone': 'UTC',
        },
        'instrument': {
            'ticker': 'MOCK', 'tickerid': 'TEST:MOCK', 'type': 'crypto',
            'currency': 'USDT', 'basecurrency': 'ETH', 'description': '',
            'volumetype': '',
        },
        'execution': {
            'initial_capital': 10000, 'point_value': 1, 'account_fx': 1,
            'price_tick': price_tick, 'slippage_ticks': 0,
            'fee_kind': 'CashPerExecution', 'fee_value': 0,
            'quantity_grid': None, 'close_execution': 'NextEligiblePoint',
            'max_abs_units': None, 'max_open_lots': None,
            'allowed_open_directions': 3, 'initial_margin_fraction': None,
        },
    }
    if penetration != 'OMIT':
        body['execution']['limit_fill_penetration_ticks'] = penetration
    path.write_text(json.dumps(body))


def read_ledger(path):
    with sqlite3.connect(path) as db:
        ident = db.execute('SELECT identity FROM metadata WHERE singleton=1').fetchone()[0]
        inputs = db.execute(
            'SELECT input_index,canonical_json,state_hash FROM inputs ORDER BY input_index'
        ).fetchall()
        events = db.execute(
            'SELECT ordinal,input_index,event_id,payload FROM events ORDER BY ordinal'
        ).fetchall()
    return {'identity': ident, 'inputs': inputs, 'events': events}


def run_live(runner, strategy, warmup, feed, ledger, native_cfg=None, extra=None, expect_ok=True, env=None):
    cmd = [runner, 'run', '--strategy', str(strategy), '--warmup', str(warmup),
           '--mode', 'bars', '--ledger', str(ledger),
           '--webhook-url', 'http://127.0.0.1:1/unused', '--allow-insecure-http',
           '--feed', str(feed), '--max-attempts', '1']
    if native_cfg is not None:
        cmd += ['--native-config', str(native_cfg)]
    else:
        cmd += ['--script-tf', '1', '--symbol', 'TEST:MOCK', '--syminfo', 'mintick=1']
    if extra:
        cmd += extra
    proc = subprocess.run(cmd, capture_output=True, text=True, env=env)
    if expect_ok:
        assert proc.returncode == 0, (cmd, proc.returncode, proc.stdout, proc.stderr)
    else:
        assert proc.returncode != 0, (cmd, proc.returncode, proc.stdout, proc.stderr)
    return proc


def action_fills(ledger_data):
    out = []
    for _, input_index, _, payload in ledger_data['events']:
        doc = json.loads(payload)
        out.append((input_index, doc['timestamp'], doc['order']['action'], doc['order']['price']))
    return out


def main():
    assert len(sys.argv) == 4, 'usage: test_native_live_limit_fill_penetration.py <pineforge-live> <repo-root> <module>'
    runner, repo_root = sys.argv[1], Path(sys.argv[2]).resolve()
    module = sys.argv[3]  # built with the engine, without a receipt

    # Buy limit rests at 100.0 with mintick=1.0:
    # Bar 0 (ts=60000):  low=100 (0-tick touch)
    # Bar 1 (ts=120000): low=99  (1-tick penetration)
    # Bar 2 (ts=180000): low=98  (2-tick penetration)
    bar_touch = {'ts_open': 60000, 'o': 102, 'h': 103, 'l': 100, 'c': 102, 'v': 4}
    bar_pen1 = {'ts_open': 120000, 'o': 102, 'h': 103, 'l': 99, 'c': 101, 'v': 4}
    bar_pen2 = {'ts_open': 180000, 'o': 101, 'h': 102, 'l': 98, 'c': 101, 'v': 4}

    with tempfile.TemporaryDirectory(prefix='pineforge-limit-penetration-') as tmp:
        root = Path(tmp)
        runner_path = Path(runner).resolve()
        include_dirs = [repo_root / 'include']
        for candidate in (
            runner_path.parent / 'include',
            runner_path.parent.parent / 'include',
            runner_path.parent.parent / 'generated' / 'include',
        ):
            if (candidate / 'pineforge' / 'version.h').is_file():
                include_dirs.append(candidate)
                break
        else:
            gen = root / 'gen_inc' / 'pineforge'
            gen.mkdir(parents=True, exist_ok=True)
            (gen / 'version.h').write_text(
                '#pragma once\n'
                '#define PINEFORGE_VERSION_MAJOR 1\n'
                '#define PINEFORGE_VERSION_MINOR 0\n'
                '#define PINEFORGE_VERSION_PATCH 0\n'
                '#define PINEFORGE_VERSION_STRING "1.0.0"\n'
                '#define PINEFORGE_VERSION_FULL "1.0.0"\n'
                '#define PINEFORGE_GIT_SHA "unknown"\n'
            )
            include_dirs.append(root / 'gen_inc')

        warmup = root / 'warmup.csv'
        write_warmup(warmup)
        feed_3 = root / 'feed3.jsonl'
        write_feed(feed_3, [bar_touch, bar_pen1, bar_pen2])

        # Row 1: Receipt Pine library with N=1 runs with its own number, as over history;
        # non-nonnegative-integer declarations remain refused by name.
        so_cap1 = build_plugin(root, include_dirs, 'cap_n1',
                               {'PLUGIN_CAP_JSON': capabilities_json('1'), 'PLUGIN_DECLARED': 1})
        ledger_r1 = root / 'row1.sqlite3'
        run_live(runner, so_cap1, warmup, feed_3, ledger_r1)
        assert action_fills(read_ledger(ledger_r1)) == [(1, 120000, 'buy', 100)], (
            'Row 1: receipt Pine N=1 must skip touch bar (ts=60000) and fill at 1-tick penetration (ts=120000)')

        for label, literal in (('neg', '-1'), ('frac', '1.5'), ('str', '"1"')):
            so_bad = build_plugin(root, include_dirs, f'cap_bad_{label}',
                                  {'PLUGIN_CAP_JSON': capabilities_json(literal)})
            bad_ledger = root / f'row1_bad_{label}.sqlite3'
            proc = run_live(runner, so_bad, warmup, feed_3, bad_ledger, expect_ok=False)
            assert 'backtest_fill_limits_assumption' in proc.stderr, (label, proc.stderr)
            assert not bad_ledger.exists()

        # Row 2: Receipt-absent libraries. Without an engine that the runner knows:
        # (2a) cannot report -> refused, and the user's number settles it.
        # expectation corrected: runs with N taken as 0 -> refused, because a script that
        # declares another number would fill its limits too early without a word.
        so_absent = build_plugin(root, include_dirs, 'receipt_absent', {})
        ledger_r2a = root / 'row2a.sqlite3'
        proc_r2a = run_live(runner, so_absent, warmup, feed_3, ledger_r2a, expect_ok=False)
        assert 'compiled strategy cannot report backtest_fill_limits_assumption' in proc_r2a.stderr, proc_r2a.stderr
        assert '--override backtest_fill_limits_assumption=N' in proc_r2a.stderr, proc_r2a.stderr
        assert not ledger_r2a.exists()
        run_live(runner, so_absent, warmup, feed_3, ledger_r2a,
                 extra=['--override', 'backtest_fill_limits_assumption=0'])
        assert action_fills(read_ledger(ledger_r2a)) == [(0, 60000, 'buy', 100)]

        # (2b) lists it among its settings -> runs with its own number.
        listed = settings_json('backtest_fill_limits_assumption')
        so_set1 = build_plugin(root, include_dirs, 'receipt_absent_set1',
                               {'PLUGIN_SETTINGS_JSON': listed, 'PLUGIN_DECLARED': 1})
        ledger_r2b = root / 'row2b.sqlite3'
        run_live(runner, so_set1, warmup, feed_3, ledger_r2b)
        assert action_fills(read_ledger(ledger_r2b)) == [(1, 120000, 'buy', 100)]

        # (2c) built with this engine and N=2 -> that N, as in a batch run: 100 - 2 = 98 trades first.
        ledger_r2c = root / 'row2c.sqlite3'
        run_live(runner, module, warmup, feed_3, ledger_r2c,
                 env=dict(os.environ, PINEFORGE_TEST_LIMIT_TICKS='2'))
        fills = [(index, side, price) for index, _, side, price in action_fills(read_ledger(ledger_r2c))]
        assert fills == [(2, 'buy', 100)], fills

        # Row 3: --native-config execution.limit_fill_penetration_ticks accepted, defaulted, and applied.
        so_native = build_plugin(root, include_dirs, 'native_limit', {'PLUGIN_NATIVE': None})
        cfg_n2 = root / 'native_n2.json'
        write_native_cfg(cfg_n2, penetration=2)
        ledger_r3 = root / 'row3.sqlite3'
        run_live(runner, so_native, warmup, feed_3, ledger_r3, native_cfg=cfg_n2)
        assert action_fills(read_ledger(ledger_r3)) == [(2, 180000, 'buy', 100)], (
            'Row 3: native-config N=2 must stay unfilled on touch and 1-tick bars and fill on 2-tick bar')

        cfg_omit = root / 'native_omit.json'
        write_native_cfg(cfg_omit, penetration='OMIT')
        ledger_r3_omit = root / 'row3_omit.sqlite3'
        run_live(runner, so_native, warmup, feed_3, ledger_r3_omit, native_cfg=cfg_omit)
        assert action_fills(read_ledger(ledger_r3_omit)) == [(0, 60000, 'buy', 100)]

        # Row 4: --override backtest_fill_limits_assumption screened identically to Row 1.
        for label, bad_val in (('neg', '-1'), ('frac', '1.5'), ('alpha', 'abc'), ('neg0', '-0')):
            bad_ov_ledger = root / f'row4_bad_{label}.sqlite3'
            proc = run_live(runner, so_cap1, warmup, feed_3, bad_ov_ledger,
                            extra=['--override', f'backtest_fill_limits_assumption={bad_val}'],
                            expect_ok=False)
            assert 'backtest_fill_limits_assumption' in proc.stderr, (bad_val, proc.stderr)
            assert not bad_ov_ledger.exists()

        # A library that lists the number takes it by its own setter, one that doesn't leaves it to the engine.
        so_unlisted = build_plugin(root, include_dirs, 'cap_n1_unlisted',
                                   {'PLUGIN_CAP_JSON': capabilities_json('1'), 'PLUGIN_DECLARED': 1,
                                    'PLUGIN_SETTINGS_JSON': settings_json('slippage')})
        for label, strategy_so in (('ok', so_cap1), ('unlisted', so_unlisted), ('listed', so_set1)):
            ledger_r4_ok = root / f'row4_{label}.sqlite3'
            run_live(runner, strategy_so, warmup, feed_3, ledger_r4_ok,
                     extra=['--override', 'backtest_fill_limits_assumption=2'])
            assert action_fills(read_ledger(ledger_r4_ok)) == [(2, 180000, 'buy', 100)], label

        # What the library's own setter refuses stops the run, also a number like 6 that the runner could read.
        for bad_val in ('abc', '6'):
            refused_ledger = root / f'row4_refused_{bad_val}.sqlite3'
            proc = run_live(runner, so_set1, warmup, feed_3, refused_ledger,
                            extra=['--override', f'backtest_fill_limits_assumption={bad_val}'],
                            expect_ok=False)
            assert ("override 'backtest_fill_limits_assumption' refused: expected a whole number from 0 to 5"
                    in proc.stderr), (bad_val, proc.stderr)
            assert not refused_ledger.exists()

        # Row 5: Live == Replay at N=2 (> 0) for both receipt Pine and --native-config.
        so_cap2 = build_plugin(root, include_dirs, 'cap_n2',
                               {'PLUGIN_CAP_JSON': capabilities_json('2'), 'PLUGIN_DECLARED': 2})
        feed_1 = root / 'feed1.jsonl'
        feed_2 = root / 'feed2.jsonl'
        write_feed(feed_1, [bar_touch])
        write_feed(feed_2, [bar_touch, bar_pen1])

        for tag, strategy_so, ncfg in (('pine-n2', so_cap2, None), ('native-n2', so_native, cfg_n2)):
            live_ledger = root / f'row5_live_{tag}.sqlite3'
            replay_ledger = root / f'row5_replay_{tag}.sqlite3'
            # Incremental live run: touch bar (unfilled) -> 1-tick bar (unfilled) -> 2-tick bar (filled).
            run_live(runner, strategy_so, warmup, feed_1, live_ledger, native_cfg=ncfg)
            assert action_fills(read_ledger(live_ledger)) == [], (tag, 'touch bar must stay unfilled')
            run_live(runner, strategy_so, warmup, feed_2, live_ledger, native_cfg=ncfg)
            assert action_fills(read_ledger(live_ledger)) == [], (tag, '1-tick bar must stay unfilled at N=2')
            run_live(runner, strategy_so, warmup, feed_3, live_ledger, native_cfg=ncfg)
            live_data = read_ledger(live_ledger)
            assert action_fills(live_data) == [(2, 180000, 'buy', 100)], (tag, live_data)

            # Single-pass replay of the same stream into a fresh ledger.
            run_live(runner, strategy_so, warmup, feed_3, replay_ledger, native_cfg=ncfg)
            replay_data = read_ledger(replay_ledger)
            assert live_data == replay_data, (tag, 'live ledger must equal replay ledger', live_data, replay_data)

            # Recovery replay against the committed live ledger.
            rec_proc = run_live(runner, strategy_so, warmup, feed_3, live_ledger, native_cfg=ncfg)
            rec_summary = json.loads(rec_proc.stdout)
            assert rec_summary['inputs_processed'] == 0 and rec_summary['prefix_skipped'] == 3, rec_summary
            assert read_ledger(live_ledger) == replay_data

    print('Engine #1161 limit_fill_penetration_ticks runner tests passed (all 5 rows)')


if __name__ == '__main__':
    main()


