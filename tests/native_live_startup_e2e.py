"""CLI contract for native runner startup/identity. Python orchestrates only."""
import json
import hashlib
import base64
import os
import re
import sqlite3
import subprocess
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from native_live_receipts import receipts_by_sequence
from generate_native_live_opaque_report_golden import (
    GOLDEN, INPUT_COUNT, MAIN_REVISION, capture, command, fixture_digest, write_fixture,
)

(runner, legacy_library, native_example, absent, unknown, no_export, stub) = sys.argv[1:8]


def ledger_bound(path):
    path = Path(path)
    if not path.exists():
        return False
    try:
        with sqlite3.connect(path) as db:
            row = db.execute(
                "SELECT name FROM sqlite_master WHERE type='table' AND name='metadata'"
            ).fetchone()
            return row is not None
    except sqlite3.Error:
        return False


def identity_of(path):
    with sqlite3.connect(path) as db:
        return db.execute('SELECT identity FROM metadata WHERE singleton=1').fetchone()[0]


def native_config(path, **clock):
    limit_penetration = clock.pop('limit_fill_penetration_ticks', None)
    has_limit_penetration = 'limit_fill_penetration_ticks_raw' in clock
    limit_penetration_raw = clock.pop('limit_fill_penetration_ticks_raw', None)
    body = {
        'run': {'session_key': clock.pop('session_key', 'live-1'),
                'run_number': clock.pop('run_number', 1)},
        'clock': {
            'input_tf': clock.pop('input_tf', '1'),
            'script_tf': clock.pop('script_tf', '10'),
            'timezone': clock.pop('timezone', 'UTC'),
            'session': clock.pop('session', '24x7'),
            'chart_timezone': clock.pop('chart_timezone', ''),
        },
        'instrument': {
            'ticker': 'MOCK', 'tickerid': 'TEST:MOCK', 'type': 'crypto',
            'currency': 'USDT', 'basecurrency': 'ETH', 'description': '',
            'volumetype': '',
        },
        'execution': {
            'initial_capital': 10000, 'point_value': 1, 'account_fx': 1,
            'price_tick': 0.01, 'slippage_ticks': 0,
            'fee_kind': 'CashPerExecution', 'fee_value': 6,
            'quantity_grid': None, 'close_execution': 'NextEligiblePoint',
            'max_abs_units': None, 'max_open_lots': None,
            'allowed_open_directions': 3, 'initial_margin_fraction': None,
        },
    }
    if has_limit_penetration:
        body['execution']['limit_fill_penetration_ticks'] = limit_penetration_raw
    elif limit_penetration is not None:
        body['execution']['limit_fill_penetration_ticks'] = limit_penetration
    path.write_text(json.dumps(body))


def warmup_csv(path, rows):
    text = 'timestamp,open,high,low,close,volume\n'
    for ts in rows:
        text += f'{ts},100,102,99,101,4\n'
    path.write_text(text)


def invoke(args, success=True):
    p = subprocess.run(args, capture_output=True, text=True)
    if success:
        assert p.returncode == 0, (p.returncode, p.stdout, p.stderr)
        return json.loads(p.stdout) if p.stdout.strip().startswith('{') else p
    assert p.returncode != 0, (p.returncode, p.stdout, p.stderr)
    return p


def base_cmd(strategy, warmup, ledger, config=None, extra=None):
    cmd = [runner, 'run', '--strategy', strategy, '--warmup', str(warmup),
           '--mode', 'bars', '--ledger', str(ledger),
           '--webhook-url', 'http://127.0.0.1:1/unused',
           '--allow-insecure-http', '--feed', str(Path(warmup).with_suffix('.jsonl'))]
    Path(warmup).with_suffix('.jsonl').write_text('')
    if config is not None:
        cmd += ['--native-config', str(config)]
    else:
        cmd += ['--script-tf', '1', '--symbol', 'TEST:MOCK']
    if extra:
        cmd += extra
    return cmd


def receipts_match_ledger_order(received_bytes, event_rows):
    return list(received_bytes) == [row[4] for row in event_rows]


def engine_layout_stamp():
    # The runtime's own stamp, read from the header it is built from (as
    # native_live_equivalence_e2e.py reads PF_ABI_VERSION), so a layout bump
    # needs no edit here.
    header = (Path(__file__).resolve().parents[1] / 'include/pineforge/pineforge.h').read_text()
    found = re.findall(r'^#define PF_STREAM_ENGINE_LAYOUT_VERSION (\d+)u?\s*$', header, re.M)
    assert len(found) == 1, ('pineforge.h must define PF_STREAM_ENGINE_LAYOUT_VERSION once', found)
    return int(found[0])


def module_layout(probe, module):
    result = subprocess.run([probe, runner, module, 'module-layout'],
                            capture_output=True, text=True)
    assert result.returncode == 0, (result.returncode, result.stdout, result.stderr)
    return json.loads(result.stdout)


def engine_layout_proof(probe):
    current = engine_layout_stamp()
    assert module_layout(probe, native_example) == {'has_stamp': True, 'version': current}, (
        'the normally linked native example must export the current engine layout stamp')
    with tempfile.TemporaryDirectory(prefix='pineforge-engine-layout-') as temporary:
        root = Path(temporary)
        write_fixture(root)
        _, _, output = capture(runner, native_example, root, interval=2)
        lines = output.splitlines(keepends=True)
        deltas = [json.loads(line) for line in lines[:-1]]
        summary = json.loads(lines[-1])
        assert summary['inputs_committed'] == summary['inputs_processed'] == INPUT_COUNT
        assert len(deltas) == INPUT_COUNT + 1, 'expected each commit plus the EOF ratio refresh'
        for cursor, delta in enumerate(deltas[:-1], 1):
            assert delta['schema_version'] == 'pineforge-native-report-delta/v1'
            assert delta['input_cursor'] == cursor
            # Only cumulative_report's accumulator branch supplies this marker.
            assert delta['ratios_as_of_input'] == cursor // 2 * 2, (
                'the Strategy loader must select the accumulator', cursor, delta)
        assert deltas[-1]['schema_version'] == 'pineforge-native-report-delta/v1'
        assert deltas[-1]['input_cursor'] == deltas[-1]['ratios_as_of_input'] == INPUT_COUNT
        with sqlite3.connect(root / 'ledger.sqlite3') as db:
            stored = db.execute('SELECT input_cursor,payload FROM report_snapshots '
                                'ORDER BY input_cursor').fetchall()
        assert [cursor for cursor, _ in stored] == list(range(INPUT_COUNT + 1))
        for cursor, payload in stored:
            assert json.loads(payload)['ratios_as_of_input'] == cursor // 2 * 2
            if cursor:
                assert lines[cursor - 1] == (
                    b'{"input_cursor":' + str(cursor).encode() + b',' +
                    payload.encode()[1:] + b'\n'), 'stdout must mirror the committed delta bytes'
    print('native engine layout: stamped module uses interval accumulator and EOF refresh')


def old_layout_refusal_proof(probe, declared=2):
    # Module admission (runner/main.cpp, Strategy::load, and runner/README.md):
    # a module that declares a nonzero engine layout stamp other than the
    # runtime's own is refused before strategy_create, so the run ends with
    # exit status 1 and the one message line below, writes no output and
    # creates no ledger. Modules that omit the stamp or declare 0 are admitted
    # on the public report path (opaque_report_proof covers that case). The
    # control module declares 2 by default; the prior-release control declares
    # 5, the stamp a module built against 1.14.x headers carries; the stamp-6
    # control declares 6, the stamp prior to layout version 7.
    assert module_layout(probe, stub) == {'has_stamp': True, 'version': declared}, (
        'the old-layout control module must export the stamp it is built to declare')
    with tempfile.TemporaryDirectory(prefix='pineforge-old-layout-') as temporary:
        root = Path(temporary)
        write_fixture(root)
        result = subprocess.run(command(runner, stub, root),
                                input=(root / 'feed.jsonl').read_bytes(),
                                capture_output=True)
        assert result.returncode == 1, (
            'a mismatched engine layout stamp must end the run with status 1',
            result.returncode, result.stdout, result.stderr)
        refusal = ('pineforge-live: strategy engine layout mismatch: '
                   f'module={declared} runtime={engine_layout_stamp()}')
        assert refusal in result.stderr.decode('utf-8', 'replace').splitlines(), (
            'the refusal line is missing', result.stderr)
        assert result.stdout == b'', ('a refused module must produce no output', result.stdout)
        assert [entry.name for entry in root.iterdir() if entry.name.startswith('ledger')] == [], (
            'a refused module must not create a ledger',
            sorted(entry.name for entry in root.iterdir()))
    print(f'old layout: a stamp-{declared} module is refused at admission, with no output and no ledger: '
          f'{refusal}')


def opaque_report_proof(probe):
    assert module_layout(probe, stub) == {'has_stamp': False, 'version': None}, (
        'the int-handle module must export no engine layout stamp')
    with tempfile.TemporaryDirectory(prefix='pineforge-opaque-report-') as temporary:
        root = Path(temporary)
        default = root / 'default'
        interval = root / 'interval'
        default.mkdir()
        interval.mkdir()
        for directory in (default, interval):
            write_fixture(directory)
        deployment, rows, output = capture(runner, stub, default)
        _, interval_rows, interval_output = capture(runner, stub, interval, interval=2)
        for stream in (output, interval_output):
            documents = [json.loads(line) for line in stream.splitlines()]
            deltas, summary = documents[:-1], documents[-1]
            assert summary['inputs_committed'] == summary['inputs_processed'] == INPUT_COUNT
            assert len(deltas) == INPUT_COUNT, 'opaque reports must have no EOF ratio patch'
            for cursor, delta in enumerate(deltas, 1):
                assert delta['schema_version'] == 'pineforge-native-report-delta/v1'
                assert delta['input_cursor'] == cursor
                assert 'ratios_as_of_input' not in delta and 'ratio_context' not in delta, (
                    'the opaque module must take fill_report even at K=2', delta)
                report = delta['fields']['report']
                profit = 1.25 * cursor * (cursor + 1) / 2
                assert report['net_profit'] == profit and report['trades_len'] == cursor
                assert delta['arrays']['trades']['items'][-1]['pnl'] == 1.25 * cursor
                assert delta['arrays']['equity_curve']['items'][-1]['equity'] == (
                    10000 + profit + 0.5 * cursor)
                assert delta['fields']['state_hash'] == str(cursor + 1)
        for ledger in (rows, interval_rows):
            snapshots = json.loads(ledger)['report_snapshots']
            assert [cursor for cursor, _ in snapshots] == list(range(INPUT_COUNT + 1))
            assert all('ratios_as_of_input' not in json.loads(payload)
                       for _, payload in snapshots)
        assert GOLDEN.is_file(), (
            f'missing main-runner golden: {GOLDEN}; on the lab run '
            'tests/generate_native_live_opaque_report_golden.py with --main-source, '
            '--main-runner and --stub, then commit the golden; do not use the fix runner')
        golden = json.loads(GOLDEN.read_text())
        assert golden['source_revision'] == MAIN_REVISION
        assert golden['fixture_sha256'] == fixture_digest(default)
        assert golden['stub_source_sha256'] == hashlib.sha256(
            (Path(__file__).parent / 'test_live_contract_plugins.cpp').read_bytes()).hexdigest()
        reference_deployment = golden['deployment'].encode('ascii')
        assert len(reference_deployment) == 64 and all(
            byte in b'0123456789abcdef' for byte in reference_deployment)
        for key, actual in (('ledger_base64', rows), ('jsonl_base64', output)):
            expected = base64.b64decode(golden[key], validate=True)
            assert reference_deployment in expected
            # Identity includes the module binary and varies across toolchains.
            # Rebind only that identity in the golden; actual bytes stay intact.
            expected = expected.replace(reference_deployment, deployment.encode('ascii'))
            assert actual == expected, f'opaque fill_report bytes differ from main: {key}'
    print('opaque layout: changing fill_report bytes match main; K=2 has no ratio marker')


if len(sys.argv) > 8:
    assert len(sys.argv) == 10, 'expected module probe and layout proof case'
    probe, proof = sys.argv[8:]
    if proof == 'engine-layout':
        engine_layout_proof(probe)
    elif proof == 'opaque-report':
        opaque_report_proof(probe)
    elif proof == 'old-layout-report':
        old_layout_refusal_proof(probe)
    elif proof == 'prior-release-layout-report':
        old_layout_refusal_proof(probe, declared=5)
    elif proof == 'stamp6-layout-report':
        old_layout_refusal_proof(probe, declared=6)
    else:
        raise AssertionError(f'unknown layout proof: {proof}')
    sys.exit(0)


with tempfile.TemporaryDirectory(prefix='pineforge-native-startup-') as raw:
    root = Path(raw)
    warmup1m = root / 'w1m.csv'
    warmup_csv(warmup1m, [0, 60000, 120000])
    warmup5 = root / 'w5.csv'
    warmup_csv(warmup5, list(range(0, 1200000, 60000)))
    warmup5_gap = root / 'w5gap.csv'
    warmup_csv(warmup5_gap, [0, 60000, 180000])
    cfg = root / 'native.json'
    native_config(cfg)

    daily_cfg = root / 'native-daily-dst.json'
    native_config(daily_cfg, script_tf='D', timezone='America/New_York')
    daily_warmup = root / 'native-daily.csv'
    warmup_csv(daily_warmup, [1735707600000, 1735707660000, 1735707720000])
    daily_ledger = root / 'native-daily-dst.sqlite3'
    invoke(base_cmd(native_example, daily_warmup, daily_ledger, daily_cfg))
    assert ledger_bound(daily_ledger)

    # Bad JSON never binds a ledger.
    bad_cfg = root / 'bad.json'
    bad_cfg.write_text('{')
    ledger = root / 'bad-json.sqlite3'
    p = invoke(base_cmd(stub, warmup5, ledger, bad_cfg), success=False)
    assert 'JSON' in p.stderr
    assert not ledger_bound(ledger)

    # Unknown contract never binds a ledger.
    ledger = root / 'unknown.sqlite3'
    p = invoke(base_cmd(unknown, warmup5, ledger, cfg), success=False)
    assert 'unknown strategy execution contract' in p.stderr
    assert not ledger_bound(ledger)

    # Native-config on a legacy (query-absent) library never binds.
    ledger = root / 'legacy-native-cfg.sqlite3'
    p = invoke(base_cmd(absent, warmup5, ledger, cfg), success=False)
    assert 'native-config requires NativeMarketV1' in p.stderr
    assert not ledger_bound(ledger)

    # Missing native configure export never binds.
    ledger = root / 'no-export.sqlite3'
    p = invoke(base_cmd(no_export, warmup5, ledger, cfg), success=False)
    assert 'strategy_configure_native_v1' in p.stderr
    assert not ledger_bound(ledger)

    # Native history gap never binds.
    ledger = root / 'gap.sqlite3'
    p = invoke(base_cmd(stub, warmup5_gap, ledger, cfg), success=False)
    assert 'in-session gap' in p.stderr
    assert not ledger_bound(ledger)

    # Monthly stream input never binds.
    monthly = root / 'monthly.json'
    native_config(monthly, input_tf='M', script_tf='M')
    ledger = root / 'monthly.sqlite3'
    p = invoke(base_cmd(stub, warmup5, ledger, monthly), success=False)
    assert 'monthly' in p.stderr
    assert not ledger_bound(ledger)

    # Explicit CLI contradiction never binds.
    ledger = root / 'cli.sqlite3'
    p = invoke(base_cmd(stub, warmup5, ledger, cfg, extra=['--input-tf', '5']), success=False)
    assert 'contradicts' in p.stderr
    assert not ledger_bound(ledger)

    # Omitted CLI clock values take the file.
    ledger = root / 'omit.sqlite3'
    result = invoke(base_cmd(stub, warmup5, ledger, cfg))
    assert ledger_bound(ledger)
    first_identity = identity_of(ledger)
    assert result['inputs_committed'] == 0

    # Replay empty ledger with identical identity.
    again = invoke(base_cmd(stub, warmup5, ledger, cfg))
    assert again['inputs_committed'] == 0
    assert identity_of(ledger) == first_identity

    # Engine #1161: native-config execution.limit_fill_penetration_ticks
    # defaults to 0 (same identity as omitted), accepts positive integers
    # (distinct identity), and refuses non-integer / negative / null values.
    cfg_pen0 = root / 'native-pen0.json'
    native_config(cfg_pen0, limit_fill_penetration_ticks=0)
    ledger_pen0 = root / 'pen0.sqlite3'
    invoke(base_cmd(stub, warmup5, ledger_pen0, cfg_pen0))
    assert identity_of(ledger_pen0) == first_identity

    cfg_pen2 = root / 'native-pen2.json'
    native_config(cfg_pen2, limit_fill_penetration_ticks=2)
    ledger_pen2 = root / 'pen2.sqlite3'
    invoke(base_cmd(stub, warmup5, ledger_pen2, cfg_pen2))
    assert ledger_bound(ledger_pen2)
    assert identity_of(ledger_pen2) != first_identity
    p = invoke(base_cmd(stub, warmup5, ledger, cfg_pen2), success=False)
    assert 'identity' in p.stderr

    for bad_idx, bad_val in enumerate((-1, 1.5, '1', None, True)):
        bad_pen = root / f'native-pen-bad-{bad_idx}.json'
        native_config(bad_pen, limit_fill_penetration_ticks_raw=bad_val)
        bad_pen_ledger = root / f'pen-bad-{bad_idx}.sqlite3'
        p = invoke(base_cmd(stub, warmup5, bad_pen_ledger, bad_pen), success=False)
        assert 'limit_fill_penetration_ticks' in p.stderr, (bad_val, p.stderr)
        assert not ledger_bound(bad_pen_ledger)

    # RunIdentity / spec / library / warmup / timezone identity changes, empty ledger.
    ledger2 = root / 'run2.sqlite3'
    cfg2 = root / 'native2.json'
    native_config(cfg2, run_number=2)
    invoke(base_cmd(stub, warmup5, ledger2, cfg2))
    assert identity_of(ledger2) != first_identity
    p = invoke(base_cmd(stub, warmup5, ledger, cfg2), success=False)
    assert 'identity' in p.stderr
    assert identity_of(ledger) == first_identity

    cfg_tz = root / 'tz.json'
    native_config(cfg_tz, timezone='UTC+5')
    p = invoke(base_cmd(stub, warmup5, ledger, cfg_tz), success=False)
    assert 'identity' in p.stderr

    cfg_lib = root / 'same.json'
    native_config(cfg_lib)
    p = invoke(base_cmd(no_export, warmup5, ledger, cfg_lib), success=False)
    # Fails at missing export or identity; must not deliver and must keep original identity.
    assert identity_of(ledger) == first_identity

    other_warmup = root / 'w5b.csv'
    warmup_csv(other_warmup, list(range(0, 1260000, 60000)))
    p = invoke(base_cmd(stub, other_warmup, ledger, cfg), success=False)
    assert 'identity' in p.stderr
    assert identity_of(ledger) == first_identity

    # A query-absent library with the current ABI stays legacy (no native identity schema).
    legacy_ledger = root / 'legacy.sqlite3'
    legacy_proc = subprocess.run(base_cmd(absent, warmup1m, legacy_ledger),
                                 capture_output=True, text=True)
    assert legacy_proc.returncode == 0, (legacy_proc.returncode, legacy_proc.stdout, legacy_proc.stderr)
    assert 'backtest_fill_limits_assumption' in legacy_proc.stderr and 'as 0' in legacy_proc.stderr, (
        'receipt-absent library without reporting must emit named notice for N=0', legacy_proc.stderr)
    assert ledger_bound(legacy_ledger)
    ident = identity_of(legacy_ledger)
    assert len(ident) == 64

    # Engine #1161: --override backtest_fill_limits_assumption screening.
    for bad_idx, bad_val in enumerate(('-1', '1.5', 'abc', '-0', '', '2147483648')):
        bad_ov_ledger = root / f'bad-ov-{bad_idx}.sqlite3'
        p = invoke(base_cmd(absent, warmup1m, bad_ov_ledger,
                            extra=['--override', f'backtest_fill_limits_assumption={bad_val}']),
                   success=False)
        assert 'backtest_fill_limits_assumption' in p.stderr, (bad_val, p.stderr)
        assert not ledger_bound(bad_ov_ledger)
    ok_ov_ledger = root / 'ok-ov.sqlite3'
    ok_ov_proc = subprocess.run(
        base_cmd(absent, warmup1m, ok_ov_ledger,
                 extra=['--override', 'backtest_fill_limits_assumption=2']),
        capture_output=True, text=True)
    assert ok_ov_proc.returncode == 0, (ok_ov_proc.returncode, ok_ov_proc.stdout, ok_ov_proc.stderr)
    assert 'taking backtest_fill_limits_assumption as 0' not in ok_ov_proc.stderr, ok_ov_proc.stderr
    assert ledger_bound(ok_ov_ledger)
    # Changing a legacy input changes identity; wider native input is refused.
    p = invoke(base_cmd(absent, warmup1m, legacy_ledger, extra=['--input', 'changed=1']),
               success=False)
    assert 'identity' in p.stderr
    wider_cfg = root / 'wider-native.json'
    native_config(wider_cfg, input_tf='5')
    p = invoke(base_cmd(legacy_library, warmup1m, root / 'legacy-real-nativecfg.sqlite3', wider_cfg),
               success=False)
    assert 'input-tf currently must be 1 minute' in p.stderr, p.stderr
    assert not ledger_bound(root / 'legacy-real-nativecfg.sqlite3')

    # Real native example: nonempty physical actions, durable delivery failure,
    # replay of committed state/action bytes, retry, then an idle replay.
    received = []
    received_bytes = []
    receiver_status = 503

    def ledger_rows(path):
        with sqlite3.connect(path) as db:
            return {
                'identity': identity_of(path),
                'inputs': db.execute('SELECT input_index,canonical_json,state_hash '
                                     'FROM inputs ORDER BY input_index').fetchall(),
                'events': db.execute('SELECT ordinal,input_index,input_position,event_id,payload,'
                                     'attempts,acknowledged FROM events ORDER BY ordinal').fetchall(),
            }

    class Receiver(BaseHTTPRequestHandler):
        protocol_version = 'HTTP/1.1'
        def do_POST(self):
            raw = self.rfile.read(int(self.headers['Content-Length']))
            received.append(json.loads(raw))
            received_bytes.append(raw.decode('utf-8'))
            self.send_response(receiver_status)
            self.send_header('Content-Length', '0')
            self.end_headers()
        def log_message(self, *args):
            pass

    server = ThreadingHTTPServer(('127.0.0.1', 0), Receiver)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        example_ledger = root / 'example.sqlite3'
        example_warmup = root / 'native-example-warmup.csv'
        warmup_csv(example_warmup, list(range(0, 600000, 60000)))
        example_feed = root / 'native-example.jsonl'
        feed_rows = [{'type': 'bar', 'bar': {
            'ts_open': 600000 + i * 60000, 'o': 100, 'h': 102, 'l': 99, 'c': 101, 'v': 0.8,
        }} for i in range(40)]
        example_feed.write_text(''.join(json.dumps(row) + '\n' for row in feed_rows))
        # The byte checks below use receipt order. One in-flight request makes
        # both initial delivery and offline redelivery preserve ordinal order.
        example_url = f'http://127.0.0.1:{server.server_port}/webhook'
        example_routes = root / 'native-example-routes.json'
        os.environ['PINEFORGE_NATIVE_STARTUP_HMAC'] = 'native-startup-fixture'
        example_routes.write_text(json.dumps({
            'schema_version': 1, 'default_target': 'default',
            'targets': {'default': {'url': example_url,
                                    'secret_env': 'PINEFORGE_NATIVE_STARTUP_HMAC'}},
            'rules': [],
            'delivery': {'max_in_flight': 1, 'transport_retries': 0},
        }))
        # Routed delivery reads transport_retries from this document;
        # --max-attempts only configures the non-routed path.
        example_cmd = [runner, 'run', '--strategy', native_example, '--warmup', str(example_warmup),
                       '--mode', 'bars', '--ledger', str(example_ledger),
                       '--webhook-url', example_url, '--webhook-routes', str(example_routes),
                       '--allow-insecure-http', '--feed', str(example_feed),
                       '--native-config', str(cfg), '--name', 'native-example']
        failed_delivery = invoke(example_cmd + ['--max-attempts', '1'])
        assert failed_delivery['webhook_failures'] == 2, failed_delivery
        failed_rows = ledger_rows(example_ledger)
        assert len(received) == 2, received
        assert len(failed_rows['events']) == 2, failed_rows
        assert all(row[5:] == (1, 0) for row in failed_rows['events']), failed_rows
        assert len(failed_rows['inputs']) == len(feed_rows), failed_rows
        assert all(row[2].isdigit() and int(row[2]) != 0 for row in failed_rows['inputs'])
        receipt_sequence = lambda body: json.loads(body)['sequence']
        failed_payloads = receipts_by_sequence(received_bytes, receipt_sequence)
        assert receipts_match_ledger_order(received_bytes[:2], failed_rows['events'])
        assert not receipts_match_ledger_order(
            list(reversed(received_bytes[:2])), failed_rows['events'])
        assert failed_payloads == receipts_by_sequence(
            (row[4] for row in failed_rows['events']), receipt_sequence)

        receiver_status = 200
        example = invoke(example_cmd)
        assert example['inputs_committed'] == len(feed_rows), example
        assert example['prefix_skipped'] == len(failed_rows['inputs']), example
        assert len(received) == 2, received
        redelivery = invoke([runner, 'redeliver', '--ledger', str(example_ledger),
                             '--deployment', identity_of(example_ledger),
                             '--target', 'default', '--failed-only'])
        assert redelivery['delivered'] == 2, redelivery
        committed_rows = ledger_rows(example_ledger)
        assert len(committed_rows['events']) == 2, committed_rows
        assert len(received) == 4, received
        replayed_payloads = receipts_by_sequence(received_bytes[2:], receipt_sequence)
        assert receipts_match_ledger_order(received_bytes[2:], committed_rows['events'])
        assert replayed_payloads == failed_payloads
        assert committed_rows['inputs'][:len(failed_rows['inputs'])] == failed_rows['inputs']
        assert committed_rows['events'][0][:5] == failed_rows['events'][0][:5]
        assert committed_rows['events'][0][5:] == (2, 1), committed_rows
        assert committed_rows['events'][1][5:] == (2, 1), committed_rows
        assert receipts_by_sequence((row[4] for row in committed_rows['events']), receipt_sequence) == replayed_payloads
        assert len({row[3] for row in committed_rows['events']}) == 2
        actions = [json.loads(row[4]) for row in committed_rows['events']]
        assert [(a['timestamp'], a['order']['action'], a['order']['contracts'],
                 a['order']['price'], a['order']['reduce_only']) for a in actions] == [
                     (600000, 'buy', 1, 100, False),
                     (2400000, 'sell', 1, 100, True),
                 ], actions
        assert actions[0]['order']['entry_incarnation'] == actions[1]['order']['entry_incarnation'] == 1
        assert all(row[2].isdigit() and int(row[2]) != 0 for row in committed_rows['inputs'])

        prior = list(received_bytes)
        replay = invoke(example_cmd)
        assert replay['inputs_processed'] == 0
        assert replay['prefix_skipped'] == len(feed_rows)
        assert received_bytes == prior
        assert ledger_rows(example_ledger) == committed_rows

        evidence_dir = os.environ.get('PINEFORGE_NATIVE_RUNNER_EVIDENCE')
        if evidence_dir:
            evidence = Path(evidence_dir)
            evidence.mkdir(parents=True, exist_ok=True)
            receipt = {
                'schemaVersion': 'pineforge-native-runner-replay-evidence/v1',
                'sourceSha256': hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                'runnerSha256': hashlib.sha256(Path(runner).read_bytes()).hexdigest(),
                'librarySha256': hashlib.sha256(Path(native_example).read_bytes()).hexdigest(),
                'config': json.loads(cfg.read_text()),
                'warmupCsv': example_warmup.read_text(), 'inputs': feed_rows,
                'failedDeliveryRows': failed_rows, 'committedRows': committed_rows,
                'receivedPayloadBytes': received_bytes,
                'recoveredSummary': example, 'idleReplaySummary': replay,
            }
            (evidence / 'native-runner-replay.json').write_text(json.dumps(receipt, indent=2) + '\n')
            with sqlite3.connect(example_ledger) as src, sqlite3.connect(evidence / 'native-runner.sqlite3') as dest:
                src.backup(dest)

        # Engine #1161: real NativeMarketV1 kernel carries limit_fill_penetration_ticks
        # through pf_native_run_spec_v1 -> src/c_abi.cpp -> NativeRunSpec.
        # Nonzero N folds into the kernel's continuation digest (inputs.state_hash),
        # while N=0 matches omitted N identically.
        pen0_cfg = root / 'example-pen0.json'
        native_config(pen0_cfg, limit_fill_penetration_ticks=0)
        pen0_ledger = root / 'example-pen0.sqlite3'
        invoke([runner, 'run', '--strategy', native_example, '--warmup', str(example_warmup),
                '--mode', 'bars', '--ledger', str(pen0_ledger),
                '--webhook-url', example_url, '--webhook-routes', str(example_routes),
                '--allow-insecure-http', '--feed', str(example_feed),
                '--native-config', str(pen0_cfg), '--name', 'native-example'])
        pen0_rows = ledger_rows(pen0_ledger)
        assert pen0_rows['identity'] == committed_rows['identity']
        assert pen0_rows['inputs'] == committed_rows['inputs']

        pen2_cfg = root / 'example-pen2.json'
        native_config(pen2_cfg, limit_fill_penetration_ticks=2)
        pen2_ledger = root / 'example-pen2.sqlite3'
        pen2_cmd = [runner, 'run', '--strategy', native_example, '--warmup', str(example_warmup),
                    '--mode', 'bars', '--ledger', str(pen2_ledger),
                    '--webhook-url', example_url, '--webhook-routes', str(example_routes),
                    '--allow-insecure-http', '--feed', str(example_feed),
                    '--native-config', str(pen2_cfg), '--name', 'native-example']
        invoke(pen2_cmd)
        pen2_rows = ledger_rows(pen2_ledger)
        assert pen2_rows['identity'] != committed_rows['identity']
        assert len(pen2_rows['inputs']) == len(feed_rows)
        assert [r[2] for r in pen2_rows['inputs']] != [r[2] for r in committed_rows['inputs']], (
            'src/c_abi.cpp must forward limit_fill_penetration_ticks into NativeRunSpec')
        pen2_replay = invoke(pen2_cmd)
        assert pen2_replay['inputs_processed'] == 0
        assert pen2_replay['prefix_skipped'] == len(feed_rows)
        assert ledger_rows(pen2_ledger) == pen2_rows
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)

print('native runner startup/identity CLI contract passed')
